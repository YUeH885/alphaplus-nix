// SPDX-License-Identifier: GPL-2.0-or-later
#include <alsa/asoundlib.h>
#include <glib-unix.h>
#include <libmm-glib.h>

#define OPEN_RETRY_DELAY_MS 500
#define OPEN_MAX_RETRIES 10

struct call_audio {
	MMManager *manager;
	GMainLoop *loop;
	snd_pcm_t *playback;
	snd_pcm_t *capture;
	guint update;
	guint retry;
	guint retry_count;
	guint64 query_generation;
	guint pending_queries;
	gboolean found_active_call;
	gboolean shutting_down;
};

struct voice_query {
	struct call_audio *audio;
	guint64 generation;
};

static void cancel_retry(struct call_audio *audio)
{
	if (audio->retry) {
		g_source_remove(audio->retry);
		audio->retry = 0;
	}
	audio->retry_count = 0;
}

static void stop_audio(struct call_audio *audio)
{
	cancel_retry(audio);
	g_clear_pointer(&audio->capture, snd_pcm_close);
	g_clear_pointer(&audio->playback, snd_pcm_close);
}

static int read_ctl_bool(snd_ctl_t *ctl, const char *name, gboolean *out)
{
	snd_ctl_elem_id_t *id;
	snd_ctl_elem_value_t *val;
	int ret;

	snd_ctl_elem_id_alloca(&id);
	snd_ctl_elem_value_alloca(&val);
	snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
	snd_ctl_elem_id_set_name(id, name);
	snd_ctl_elem_value_set_id(val, id);

	ret = snd_ctl_elem_read(ctl, val);
	if (ret < 0)
		return ret;

	*out = snd_ctl_elem_value_get_boolean(val, 0) != 0;
	return 0;
}

static int read_ctl_enum_name(snd_ctl_t *ctl, const char *name,
			      char *buf, size_t len)
{
	snd_ctl_elem_id_t *id;
	snd_ctl_elem_info_t *info;
	snd_ctl_elem_value_t *val;
	unsigned int idx;
	int ret;

	snd_ctl_elem_id_alloca(&id);
	snd_ctl_elem_info_alloca(&info);
	snd_ctl_elem_value_alloca(&val);
	snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
	snd_ctl_elem_id_set_name(id, name);
	snd_ctl_elem_value_set_id(val, id);

	ret = snd_ctl_elem_read(ctl, val);
	if (ret < 0)
		return ret;

	idx = snd_ctl_elem_value_get_enumerated(val, 0);
	snd_ctl_elem_info_set_id(info, id);
	snd_ctl_elem_info_set_item(info, idx);
	ret = snd_ctl_elem_info(ctl, info);
	if (ret < 0)
		return ret;

	g_strlcpy(buf, snd_ctl_elem_info_get_item_name(info), len);
	return 0;
}

static int write_ctl_enum_name(snd_ctl_t *ctl, const char *name,
			       const char *item_name)
{
	snd_ctl_elem_id_t *id;
	snd_ctl_elem_info_t *info;
	snd_ctl_elem_value_t *val;
	unsigned int i, count;
	int ret;

	snd_ctl_elem_id_alloca(&id);
	snd_ctl_elem_info_alloca(&info);
	snd_ctl_elem_value_alloca(&val);
	snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
	snd_ctl_elem_id_set_name(id, name);
	snd_ctl_elem_info_set_id(info, id);

	ret = snd_ctl_elem_info(ctl, info);
	if (ret < 0)
		return ret;

	count = snd_ctl_elem_info_get_items(info);
	for (i = 0; i < count; i++) {
		snd_ctl_elem_info_set_item(info, i);
		if (snd_ctl_elem_info(ctl, info) < 0)
			continue;
		if (g_strcmp0(snd_ctl_elem_info_get_item_name(info), item_name) == 0) {
			snd_ctl_elem_value_set_id(val, id);
			snd_ctl_elem_value_set_enumerated(val, 0, i);
			return snd_ctl_elem_write(ctl, val);
		}
	}

	return -ENOENT;
}

/*
 * Match the Q6Voice CVP calibration profile and dual-mic primary/reference
 * channel order to the active output/input hardware route.
 */
static unsigned int configure_voice_profile(void)
{
	snd_ctl_t *ctl = NULL;
	gboolean bt_rx = FALSE, tfa_on = FALSE;
	char mux5[32] = "";
	const char *profile = "Handset DMIC";
	unsigned int tx_channels = 2;

	if (snd_ctl_open(&ctl, "hw:LMG820N", 0) < 0)
		return 1;

	read_ctl_bool(ctl, "SLIMBUS_7_RX Voice Mixer VoiceMMode1", &bt_rx);
	read_ctl_bool(ctl, "TFA9872 Switch", &tfa_on);
	read_ctl_enum_name(ctl, "AMIC MUX5", mux5, sizeof(mux5));

	if (bt_rx) {
		profile = "Bluetooth SCO";
		tx_channels = 1;
	} else if (g_strcmp0(mux5, "ADC2") == 0) {
		profile = "Headset SMIC";
		tx_channels = 1;
	} else if (tfa_on) {
		profile = "Speaker DMIC";
		tx_channels = 2;
		/* Speakerphone endfire uses top mic (ADC3) as primary, bottom (ADC1) as ref. */
		write_ctl_enum_name(ctl, "AMIC MUX5", "ADC3");
		write_ctl_enum_name(ctl, "AMIC MUX6", "ADC1");
	} else {
		profile = "Handset DMIC";
		tx_channels = 2;
		/* Handset endfire uses bottom mic (ADC1) as primary, top (ADC3) as ref. */
		write_ctl_enum_name(ctl, "AMIC MUX5", "ADC1");
		write_ctl_enum_name(ctl, "AMIC MUX6", "ADC3");
	}

	if (write_ctl_enum_name(ctl, "Q6Voice Profile", profile) < 0)
		g_warning("Could not select Q6Voice Profile '%s'", profile);
	else
		g_message("Selected Q6Voice Profile '%s' (%u TX ch)", profile, tx_channels);

	snd_ctl_close(ctl);
	return tx_channels;
}

static int open_voice_pcm(snd_pcm_t **pcm, snd_pcm_stream_t stream,
			  unsigned int channels)
{
	int ret;

	ret = snd_pcm_open(pcm, "alphaplus_voice", stream, SND_PCM_NONBLOCK);
	if (ret < 0)
		return ret;

	return snd_pcm_set_params(*pcm, SND_PCM_FORMAT_S16_LE,
				  SND_PCM_ACCESS_RW_INTERLEAVED, channels, 16000,
				  0, 512000);
}

static gboolean update_audio(gpointer data);

static gboolean retry_audio(gpointer data)
{
	struct call_audio *audio = data;

	audio->retry = 0;
	if (!audio->shutting_down && !audio->update)
		audio->update = g_idle_add(update_audio, audio);
	return G_SOURCE_REMOVE;
}

static void apply_audio_state(struct call_audio *audio, gboolean active_call)
{
	int ret;

	if (audio->shutting_down)
		return;

	if (!active_call) {
		if (audio->playback) {
			stop_audio(audio);
			g_message("Stopped the modem voice audio path");
		} else {
			cancel_retry(audio);
		}
		return;
	}

	if (audio->playback) {
		cancel_retry(audio);
		return;
	}

	unsigned int tx_channels = configure_voice_profile();

	ret = open_voice_pcm(&audio->playback, SND_PCM_STREAM_PLAYBACK, 1);
	if (ret >= 0)
		ret = open_voice_pcm(&audio->capture, SND_PCM_STREAM_CAPTURE,
				     tx_channels);
	if (ret < 0) {
		g_clear_pointer(&audio->capture, snd_pcm_close);
		g_clear_pointer(&audio->playback, snd_pcm_close);
		g_warning("Could not start the modem voice audio path: %s",
			  snd_strerror(ret));
		if (!audio->retry && audio->retry_count < OPEN_MAX_RETRIES) {
			audio->retry_count++;
			audio->retry = g_timeout_add(OPEN_RETRY_DELAY_MS, retry_audio, audio);
		}
	} else {
		cancel_retry(audio);
		g_message("Started the modem voice audio path");
	}
}

static void on_calls_listed(GObject *source, GAsyncResult *res, gpointer data)
{
	g_autofree struct voice_query *query = data;
	struct call_audio *audio = query->audio;
	g_autoptr(GError) error = NULL;
	g_autolist(MMCall) calls = mm_modem_voice_list_calls_finish(MM_MODEM_VOICE(source), res, &error);

	if (query->generation != audio->query_generation || audio->shutting_down)
		return;

	if (error) {
		g_warning("Could not read modem calls: %s", error->message);
	} else {
		for (GList *call = calls; call; call = call->next) {
			MMCallState state = mm_call_get_state(MM_CALL(call->data));
			if (state == MM_CALL_STATE_ACTIVE || state == MM_CALL_STATE_RINGING_OUT) {
				audio->found_active_call = TRUE;
				break;
			}
		}
	}

	if (--audio->pending_queries == 0)
		apply_audio_state(audio, audio->found_active_call);
}

static gboolean update_audio(gpointer data)
{
	struct call_audio *audio = data;
	g_autolist(GDBusObject) modems = NULL;

	audio->update = 0;
	if (audio->shutting_down)
		return G_SOURCE_REMOVE;

	audio->query_generation++;
	audio->pending_queries = 0;
	audio->found_active_call = FALSE;

	modems = g_dbus_object_manager_get_objects(G_DBUS_OBJECT_MANAGER(audio->manager));
	for (GList *iter = modems; iter; iter = iter->next) {
		MMModemVoice *voice = mm_object_peek_modem_voice(MM_OBJECT(iter->data));
		struct voice_query *query;

		if (!voice)
			continue;

		query = g_new(struct voice_query, 1);
		query->audio = audio;
		query->generation = audio->query_generation;
		audio->pending_queries++;
		mm_modem_voice_list_calls(voice, NULL, on_calls_listed, query);
	}

	if (audio->pending_queries == 0)
		apply_audio_state(audio, FALSE);

	return G_SOURCE_REMOVE;
}

static void queue_update(struct call_audio *audio)
{
	if (!audio->shutting_down && !audio->update)
		audio->update = g_idle_add(update_audio, audio);
}

static void on_call_signal(GDBusConnection *connection, const gchar *sender,
			   const gchar *path, const gchar *interface,
			   const gchar *signal, GVariant *parameters,
			   gpointer data)
{
	(void)connection; (void)sender; (void)path;
	(void)interface; (void)signal; (void)parameters;
	queue_update(data);
}

static void on_owner_changed(GObject *object, GParamSpec *property, gpointer data)
{
	(void)object; (void)property;
	queue_update(data);
}

static void on_object_changed(GDBusObjectManager *manager, GDBusObject *object, gpointer data)
{
	(void)manager; (void)object;
	queue_update(data);
}

static gboolean on_shutdown_signal(gpointer data)
{
	struct call_audio *audio = data;

	audio->shutting_down = TRUE;
	if (audio->loop)
		g_main_loop_quit(audio->loop);
	return G_SOURCE_REMOVE;
}

int main(void)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GDBusConnection) bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &error);
	g_autoptr(MMManager) manager = NULL;
	g_autoptr(GMainLoop) loop = NULL;
	struct call_audio audio = {};
	guint call_sub, voice_sub, sigint, sigterm;

	if (bus)
		manager = mm_manager_new_sync(bus, G_DBUS_OBJECT_MANAGER_CLIENT_FLAGS_DO_NOT_AUTO_START,
					      NULL, &error);
	if (!manager) {
		g_printerr("Could not connect to ModemManager: %s\n", error->message);
		return EXIT_FAILURE;
	}

	loop = g_main_loop_new(NULL, FALSE);
	audio.manager = manager;
	audio.loop = loop;

	g_signal_connect(manager, "notify::name-owner", G_CALLBACK(on_owner_changed), &audio);
	g_signal_connect(manager, "object-added", G_CALLBACK(on_object_changed), &audio);
	g_signal_connect(manager, "object-removed", G_CALLBACK(on_object_changed), &audio);
	call_sub = g_dbus_connection_signal_subscribe(bus, MM_DBUS_SERVICE, MM_DBUS_INTERFACE_CALL,
						      "StateChanged", NULL, NULL,
						      G_DBUS_SIGNAL_FLAGS_NONE, on_call_signal, &audio, NULL);
	voice_sub = g_dbus_connection_signal_subscribe(bus, MM_DBUS_SERVICE, MM_DBUS_INTERFACE_MODEM_VOICE,
						       NULL, NULL, NULL,
						       G_DBUS_SIGNAL_FLAGS_NONE, on_call_signal, &audio, NULL);
	sigint = g_unix_signal_add(SIGINT, on_shutdown_signal, &audio);
	sigterm = g_unix_signal_add(SIGTERM, on_shutdown_signal, &audio);

	queue_update(&audio);
	g_main_loop_run(loop);

	audio.shutting_down = TRUE;
	if (audio.update) {
		g_source_remove(audio.update);
		audio.update = 0;
	}
	g_source_remove(sigint);
	g_source_remove(sigterm);
	g_dbus_connection_signal_unsubscribe(bus, call_sub);
	g_dbus_connection_signal_unsubscribe(bus, voice_sub);
	stop_audio(&audio);
	return EXIT_SUCCESS;
}
