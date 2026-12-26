// SPDX-License-Identifier: GPL-2.0-or-later
#include <alsa/asoundlib.h>
#include <glib-unix.h>
#include <libmm-glib.h>

#define OPEN_RETRY_DELAY_MS 500
#define OPEN_MAX_RETRIES 10
#define ROUTE_DEBOUNCE_MS 100

enum voice_route {
	VOICE_ROUTE_NONE = 0,
	VOICE_ROUTE_HANDSET,
	VOICE_ROUTE_SPEAKER,
	VOICE_ROUTE_HEADSET,
	VOICE_ROUTE_HEADPHONES_INT_MIC,
	VOICE_ROUTE_BT_SCO,
};

struct call_audio {
	MMManager *manager;
	GMainLoop *loop;
	snd_pcm_t *playback;
	snd_pcm_t *capture;
	snd_ctl_t *ctl;
	guint ctl_source;
	guint route_timer;
	enum voice_route active_route;
	gboolean swapped_speaker_mic;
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

static int read_ctl_iface_bool(snd_ctl_t *ctl, snd_ctl_elem_iface_t iface,
			       const char *name, gboolean *out)
{
	snd_ctl_elem_id_t *id;
	snd_ctl_elem_value_t *val;
	int ret;

	snd_ctl_elem_id_alloca(&id);
	snd_ctl_elem_value_alloca(&val);
	snd_ctl_elem_id_set_interface(id, iface);
	snd_ctl_elem_id_set_name(id, name);
	snd_ctl_elem_value_set_id(val, id);

	ret = snd_ctl_elem_read(ctl, val);
	if (ret < 0)
		return ret;

	*out = snd_ctl_elem_value_get_boolean(val, 0) != 0;
	return 0;
}

static int read_ctl_bool(snd_ctl_t *ctl, const char *name, gboolean *out)
{
	return read_ctl_iface_bool(ctl, SND_CTL_ELEM_IFACE_MIXER, name, out);
}

static int write_ctl_bool(snd_ctl_t *ctl, const char *name, gboolean value)
{
	snd_ctl_elem_id_t *id;
	snd_ctl_elem_value_t *val;
	gboolean cur = FALSE;

	if (read_ctl_bool(ctl, name, &cur) == 0 && cur == value)
		return 0;

	snd_ctl_elem_id_alloca(&id);
	snd_ctl_elem_value_alloca(&val);
	snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
	snd_ctl_elem_id_set_name(id, name);
	snd_ctl_elem_value_set_id(val, id);
	snd_ctl_elem_value_set_boolean(val, 0, value ? 1 : 0);

	return snd_ctl_elem_write(ctl, val);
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

static void cancel_retry(struct call_audio *audio)
{
	if (audio->retry) {
		g_source_remove(audio->retry);
		audio->retry = 0;
	}
	audio->retry_count = 0;
}

static void stop_route_watch(struct call_audio *audio)
{
	if (audio->route_timer) {
		g_source_remove(audio->route_timer);
		audio->route_timer = 0;
	}
	if (audio->ctl_source) {
		g_source_remove(audio->ctl_source);
		audio->ctl_source = 0;
	}
	g_clear_pointer(&audio->ctl, snd_ctl_close);
}

static void restore_mic_mux(struct call_audio *audio)
{
	snd_ctl_t *ctl = audio->ctl;
	snd_ctl_t *local = NULL;
	char mux5[32] = "";

	if (!audio->swapped_speaker_mic)
		return;
	audio->swapped_speaker_mic = FALSE;

	if (!ctl) {
		if (snd_ctl_open(&local, "hw:LMG820N", 0) < 0)
			return;
		ctl = local;
	}

	/* Only restore the default internal order if headset mic is not active. */
	if (read_ctl_enum_name(ctl, "AMIC MUX5", mux5, sizeof(mux5)) == 0 &&
	    g_strcmp0(mux5, "ADC3") == 0) {
		write_ctl_enum_name(ctl, "AMIC MUX5", "ADC1");
		write_ctl_enum_name(ctl, "AMIC MUX6", "ADC3");
	}

	if (local)
		snd_ctl_close(local);
}

static void stop_audio(struct call_audio *audio)
{
	cancel_retry(audio);
	if (audio->route_timer) {
		g_source_remove(audio->route_timer);
		audio->route_timer = 0;
	}
	g_clear_pointer(&audio->capture, snd_pcm_close);
	g_clear_pointer(&audio->playback, snd_pcm_close);
	restore_mic_mux(audio);
	audio->active_route = VOICE_ROUTE_NONE;
	stop_route_watch(audio);
}

static enum voice_route detect_voice_route(snd_ctl_t *ctl)
{
	gboolean bt_rx = FALSE, bt_tx = FALSE, tfa_on = FALSE, sma_on = FALSE, hp_jack = FALSE;
	char mux5[32] = "";

	read_ctl_bool(ctl, "SLIMBUS_7_RX Voice Mixer VoiceMMode1", &bt_rx);
	read_ctl_bool(ctl, "VoiceMMode1 Capture Mixer SLIMBUS_7_TX", &bt_tx);
	if (bt_rx || bt_tx)
		return VOICE_ROUTE_BT_SCO;

	read_ctl_enum_name(ctl, "AMIC MUX5", mux5, sizeof(mux5));
	if (g_strcmp0(mux5, "ADC2") == 0)
		return VOICE_ROUTE_HEADSET;

	read_ctl_bool(ctl, "TFA9872 Switch", &tfa_on);
	read_ctl_bool(ctl, "SMA6101 Switch", &sma_on);
	read_ctl_iface_bool(ctl, SND_CTL_ELEM_IFACE_CARD, "Headphone Jack", &hp_jack);
	if (hp_jack && !tfa_on && !sma_on)
		return VOICE_ROUTE_HEADPHONES_INT_MIC;

	if (tfa_on)
		return VOICE_ROUTE_SPEAKER;

	return VOICE_ROUTE_HANDSET;
}

/*
 * Match the Q6Voice CVP calibration profile, VoiceMMode1 RX/TX backend mixers,
 * and dual-mic primary/reference channel order to the active hardware route.
 */
static unsigned int configure_voice_route(struct call_audio *audio,
					  snd_ctl_t *ctl,
					  enum voice_route route)
{
	const char *profile = "Handset DMIC";
	unsigned int tx_channels = 2;

	switch (route) {
	case VOICE_ROUTE_BT_SCO:
		profile = "Bluetooth SCO";
		tx_channels = 1;
		write_ctl_bool(ctl, "SEC_MI2S_RX Voice Mixer VoiceMMode1", FALSE);
		write_ctl_bool(ctl, "TERT_MI2S_RX Voice Mixer VoiceMMode1", FALSE);
		write_ctl_bool(ctl, "SLIMBUS_7_RX Voice Mixer VoiceMMode1", TRUE);
		write_ctl_bool(ctl, "VoiceMMode1 Capture Mixer SLIMBUS_0_TX", FALSE);
		write_ctl_bool(ctl, "VoiceMMode1 Capture Mixer SLIMBUS_7_TX", TRUE);
		break;
	case VOICE_ROUTE_HEADSET:
		profile = "Headset SMIC";
		tx_channels = 1;
		write_ctl_bool(ctl, "SLIMBUS_7_RX Voice Mixer VoiceMMode1", FALSE);
		write_ctl_bool(ctl, "SEC_MI2S_RX Voice Mixer VoiceMMode1", FALSE);
		write_ctl_bool(ctl, "TERT_MI2S_RX Voice Mixer VoiceMMode1", TRUE);
		write_ctl_bool(ctl, "VoiceMMode1 Capture Mixer SLIMBUS_7_TX", FALSE);
		write_ctl_bool(ctl, "VoiceMMode1 Capture Mixer SLIMBUS_0_TX", TRUE);
		audio->swapped_speaker_mic = FALSE;
		break;
	case VOICE_ROUTE_HEADPHONES_INT_MIC:
		profile = "Handset DMIC";
		tx_channels = 2;
		write_ctl_bool(ctl, "SLIMBUS_7_RX Voice Mixer VoiceMMode1", FALSE);
		write_ctl_bool(ctl, "SEC_MI2S_RX Voice Mixer VoiceMMode1", FALSE);
		write_ctl_bool(ctl, "TERT_MI2S_RX Voice Mixer VoiceMMode1", TRUE);
		write_ctl_bool(ctl, "VoiceMMode1 Capture Mixer SLIMBUS_7_TX", FALSE);
		write_ctl_bool(ctl, "VoiceMMode1 Capture Mixer SLIMBUS_0_TX", TRUE);
		write_ctl_enum_name(ctl, "AMIC MUX5", "ADC1");
		write_ctl_enum_name(ctl, "AMIC MUX6", "ADC3");
		audio->swapped_speaker_mic = FALSE;
		break;
	case VOICE_ROUTE_SPEAKER:
		profile = "Speaker DMIC";
		tx_channels = 2;
		write_ctl_bool(ctl, "SLIMBUS_7_RX Voice Mixer VoiceMMode1", FALSE);
		write_ctl_bool(ctl, "TERT_MI2S_RX Voice Mixer VoiceMMode1", FALSE);
		write_ctl_bool(ctl, "SEC_MI2S_RX Voice Mixer VoiceMMode1", TRUE);
		write_ctl_bool(ctl, "VoiceMMode1 Capture Mixer SLIMBUS_7_TX", FALSE);
		write_ctl_bool(ctl, "VoiceMMode1 Capture Mixer SLIMBUS_0_TX", TRUE);
		/* Speakerphone endfire uses top mic (ADC3) as primary, bottom (ADC1) as ref. */
		write_ctl_enum_name(ctl, "AMIC MUX5", "ADC3");
		write_ctl_enum_name(ctl, "AMIC MUX6", "ADC1");
		audio->swapped_speaker_mic = TRUE;
		break;
	case VOICE_ROUTE_HANDSET:
	default:
		profile = "Handset DMIC";
		tx_channels = 2;
		write_ctl_bool(ctl, "SLIMBUS_7_RX Voice Mixer VoiceMMode1", FALSE);
		write_ctl_bool(ctl, "TERT_MI2S_RX Voice Mixer VoiceMMode1", FALSE);
		write_ctl_bool(ctl, "SEC_MI2S_RX Voice Mixer VoiceMMode1", TRUE);
		write_ctl_bool(ctl, "VoiceMMode1 Capture Mixer SLIMBUS_7_TX", FALSE);
		write_ctl_bool(ctl, "VoiceMMode1 Capture Mixer SLIMBUS_0_TX", TRUE);
		/* Handset endfire uses bottom mic (ADC1) as primary, top (ADC3) as ref. */
		write_ctl_enum_name(ctl, "AMIC MUX5", "ADC1");
		write_ctl_enum_name(ctl, "AMIC MUX6", "ADC3");
		audio->swapped_speaker_mic = FALSE;
		break;
	}

	if (write_ctl_enum_name(ctl, "Q6Voice Profile", profile) < 0)
		g_warning("Could not select Q6Voice Profile '%s'", profile);
	else
		g_message("Selected Q6Voice Profile '%s' (%u TX ch)", profile, tx_channels);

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

static int open_voice_streams(struct call_audio *audio, enum voice_route route)
{
	unsigned int tx_channels;
	int ret;

	tx_channels = configure_voice_route(audio, audio->ctl, route);
	ret = open_voice_pcm(&audio->playback, SND_PCM_STREAM_PLAYBACK, 1);
	if (ret >= 0)
		ret = open_voice_pcm(&audio->capture, SND_PCM_STREAM_CAPTURE,
				     tx_channels);
	if (ret < 0) {
		g_clear_pointer(&audio->capture, snd_pcm_close);
		g_clear_pointer(&audio->playback, snd_pcm_close);
		audio->active_route = VOICE_ROUTE_NONE;
		return ret;
	}

	audio->active_route = route;
	return 0;
}

static gboolean on_route_debounce(gpointer data)
{
	struct call_audio *audio = data;
	enum voice_route next_route;
	int ret;

	audio->route_timer = 0;
	if (audio->shutting_down || !audio->playback || !audio->ctl)
		return G_SOURCE_REMOVE;

	next_route = detect_voice_route(audio->ctl);
	if (next_route == audio->active_route)
		return G_SOURCE_REMOVE;

	g_message("Switching active modem voice route (%d -> %d)",
		  audio->active_route, next_route);
	g_clear_pointer(&audio->capture, snd_pcm_close);
	g_clear_pointer(&audio->playback, snd_pcm_close);

	ret = open_voice_streams(audio, next_route);
	if (ret < 0) {
		g_warning("Could not switch modem voice audio route: %s",
			  snd_strerror(ret));
		if (!audio->retry && audio->retry_count < OPEN_MAX_RETRIES) {
			audio->retry_count++;
			audio->retry = g_timeout_add(OPEN_RETRY_DELAY_MS, retry_audio, audio);
		}
	} else {
		cancel_retry(audio);
	}

	return G_SOURCE_REMOVE;
}

static gboolean is_route_ctl_name(const char *name)
{
	return g_strcmp0(name, "TFA9872 Switch") == 0 ||
	       g_strcmp0(name, "SMA6101 Switch") == 0 ||
	       g_strcmp0(name, "AMIC MUX5") == 0 ||
	       g_strcmp0(name, "Headphone Jack") == 0 ||
	       g_strcmp0(name, "SLIMBUS_7_RX Voice Mixer VoiceMMode1") == 0 ||
	       g_strcmp0(name, "VoiceMMode1 Capture Mixer SLIMBUS_7_TX") == 0;
}

static gboolean on_ctl_event(gint fd, GIOCondition condition, gpointer data)
{
	struct call_audio *audio = data;
	snd_ctl_event_t *event;
	gboolean route_changed = FALSE;

	(void)fd;
	if (audio->shutting_down || !audio->ctl)
		return G_SOURCE_REMOVE;
	if (condition & (G_IO_ERR | G_IO_HUP)) {
		audio->ctl_source = 0;
		return G_SOURCE_REMOVE;
	}

	snd_ctl_event_alloca(&event);
	for (;;) {
		int ret = snd_ctl_read(audio->ctl, event);

		if (ret == -EAGAIN || ret == 0)
			break;
		if (ret < 0) {
			g_warning("ALSA control read failed: %s", snd_strerror(ret));
			audio->ctl_source = 0;
			return G_SOURCE_REMOVE;
		}
		if (snd_ctl_event_get_type(event) != SND_CTL_EVENT_ELEM)
			continue;
		if (!(snd_ctl_event_elem_get_mask(event) & SND_CTL_EVENT_MASK_VALUE))
			continue;
		if (is_route_ctl_name(snd_ctl_event_elem_get_name(event)))
			route_changed = TRUE;
	}

	if (route_changed && audio->playback) {
		if (audio->route_timer)
			g_source_remove(audio->route_timer);
		audio->route_timer = g_timeout_add(ROUTE_DEBOUNCE_MS, on_route_debounce, audio);
	}

	return G_SOURCE_CONTINUE;
}

static int start_route_watch(struct call_audio *audio)
{
	struct pollfd pfd;
	int ret;

	if (audio->ctl)
		return 0;

	ret = snd_ctl_open(&audio->ctl, "hw:LMG820N", SND_CTL_NONBLOCK);
	if (ret < 0)
		return ret;

	ret = snd_ctl_subscribe_events(audio->ctl, 1);
	if (ret < 0) {
		g_clear_pointer(&audio->ctl, snd_ctl_close);
		return ret;
	}

	if (snd_ctl_poll_descriptors(audio->ctl, &pfd, 1) > 0)
		audio->ctl_source = g_unix_fd_add(pfd.fd, G_IO_IN | G_IO_ERR | G_IO_HUP,
						  on_ctl_event, audio);
	return 0;
}

static void apply_audio_state(struct call_audio *audio, gboolean active_call)
{
	enum voice_route route;
	int ret;

	if (audio->shutting_down)
		return;

	if (!active_call) {
		if (audio->playback || audio->ctl) {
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

	ret = start_route_watch(audio);
	if (ret >= 0) {
		route = detect_voice_route(audio->ctl);
		ret = open_voice_streams(audio, route);
	}
	if (ret < 0) {
		restore_mic_mux(audio);
		stop_route_watch(audio);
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
