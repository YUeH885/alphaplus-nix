/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef __LIBCAMERA_QCOM_CAMSS_H__
#define __LIBCAMERA_QCOM_CAMSS_H__

#include <stdint.h>

#include <linux/videodev2.h>

#define QCOM_CAMSS_IFE_CONFIG_VERSION 6

#define V4L2_CID_QCOM_CAMSS_IFE_CROP (V4L2_CID_USER_BASE + 0x1251)

struct qcom_camss_ife_crop {
	uint16_t compose_width;
	uint16_t compose_height;
	uint16_t left;
	uint16_t top;
};

#define V4L2_CID_QCOM_CAMSS_BF_ROI (V4L2_CID_USER_BASE + 0x1252)

struct qcom_camss_bf_roi {
	uint16_t left;
	uint16_t top;
	uint16_t width;
	uint16_t height;
};

#define V4L2_CID_QCOM_CAMSS_LSC (V4L2_CID_USER_BASE + 0x1253)
#define V4L2_CID_QCOM_CAMSS_DEMUX (V4L2_CID_USER_BASE + 0x1254)
#define V4L2_CID_QCOM_CAMSS_BPC (V4L2_CID_USER_BASE + 0x1255)
#define V4L2_CID_QCOM_CAMSS_ABF (V4L2_CID_USER_BASE + 0x1256)
#define V4L2_CID_QCOM_CAMSS_GTM (V4L2_CID_USER_BASE + 0x1257)
#define V4L2_CID_QCOM_CAMSS_PDAF (V4L2_CID_USER_BASE + 0x1258)

struct qcom_camss_pdaf_cfg {
	uint32_t enable;
	uint8_t vc;
	uint8_t dt;
	uint16_t reserved;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
};

#define QCOM_CAMSS_LSC_H_NUM 17
#define QCOM_CAMSS_LSC_V_NUM 13
#define QCOM_CAMSS_LSC_POINTS (QCOM_CAMSS_LSC_H_NUM * QCOM_CAMSS_LSC_V_NUM)

struct qcom_camss_lsc {
	uint32_t enable;
	uint16_t r_q10[QCOM_CAMSS_LSC_POINTS];
	uint16_t gr_q10[QCOM_CAMSS_LSC_POINTS];
	uint16_t gb_q10[QCOM_CAMSS_LSC_POINTS];
	uint16_t b_q10[QCOM_CAMSS_LSC_POINTS];
};

struct qcom_camss_demux {
	uint16_t gain_q10[4];
};

#define QCOM_CAMSS_BPC_ENABLE_BPC (1U << 0)
#define QCOM_CAMSS_BPC_ENABLE_BCC (1U << 1)
#define QCOM_CAMSS_BPC_ENABLE_CROSSTALK (1U << 2)

struct qcom_camss_bpc {
	uint32_t enable;
	uint16_t sat_value;
	uint16_t fmax;
	uint16_t fmin;
	uint16_t bcc_offset;
	uint16_t offset_hot;
	uint16_t offset_cold;
};

#define QCOM_CAMSS_ABF_LUT_ENTRIES 65

#define QCOM_CAMSS_ABF_ENABLE_FILTER (1U << 0)
#define QCOM_CAMSS_ABF_ENABLE_SINGLE_BPC (1U << 1)
#define QCOM_CAMSS_ABF_ENABLE_CROSS_PLANE (1U << 2)

struct qcom_camss_abf {
	uint32_t enable;
	uint8_t act_th_r;
	uint8_t act_th_g;
	uint8_t act_th_b;
	uint8_t blk_pix_r;
	uint8_t blk_pix_g;
	uint8_t blk_pix_b;
	uint8_t bpc_max_shft;
	uint8_t bpc_min_shft;
	uint16_t bpc_offset;
	uint16_t reserved;
	uint8_t spatial_wt[4];
	uint8_t curve_offset[8];
	uint8_t edge_softness[4];
	uint16_t noise_preserve_lo;
	uint16_t noise_preserve_span;
	uint16_t noise_preserve_base[2];
	uint16_t noise_std_lut[QCOM_CAMSS_ABF_LUT_ENTRIES];
	uint16_t reserved1;
};

#define QCOM_CAMSS_GTM_ENTRIES 65

struct qcom_camss_gtm {
	uint32_t enable;
	uint32_t y_ratio_q12[QCOM_CAMSS_GTM_ENTRIES];
};

#define QCOM_CAMSS_IFE_CONFIG_BLACK_LEVEL (1U << 0)
#define QCOM_CAMSS_IFE_CONFIG_WHITE_BALANCE (1U << 1)
#define QCOM_CAMSS_IFE_CONFIG_CCM (1U << 2)
#define QCOM_CAMSS_IFE_CONFIG_GAMMA (1U << 3)

#define QCOM_CAMSS_IFE_GAMMA_CHANNELS 3
#define QCOM_CAMSS_IFE_GAMMA_ENTRIES 65

struct qcom_camss_ife_config {
	uint32_t version;
	uint32_t frame_sequence;
	uint32_t flags;
	uint32_t sensor_delay;
	uint16_t black_level;
	uint16_t black_level_comp[4];
	uint16_t reserved1;
	uint16_t wb_gain_q7[4];
	int16_t wb_offset[4];
	int16_t ccm_q7[9];
	int16_t ccm_offset[3];
	uint16_t gamma[QCOM_CAMSS_IFE_GAMMA_CHANNELS][QCOM_CAMSS_IFE_GAMMA_ENTRIES];
	uint32_t frame_duration_us;
	uint64_t sensor_timestamp;
};

#define QCOM_CAMSS_STATS_VERSION 3
#define QCOM_CAMSS_STATS_SENSOR_CONTROLS (1U << 0)
#define QCOM_CAMSS_AWB_BG_H_NUM 64
#define QCOM_CAMSS_AWB_BG_V_NUM 48
#define QCOM_CAMSS_AWB_BG_REGIONS (QCOM_CAMSS_AWB_BG_H_NUM * QCOM_CAMSS_AWB_BG_V_NUM)
#define QCOM_CAMSS_AWB_BG_REGION_SIZE 48
#define QCOM_CAMSS_BHIST_BINS 1024
#define QCOM_CAMSS_BHIST_CHANNELS 1
#define QCOM_CAMSS_BF_ROIS 25
#define QCOM_CAMSS_BF_REGION_SIZE 32
#define QCOM_CAMSS_BF_SIZE (8 + QCOM_CAMSS_BF_ROIS * QCOM_CAMSS_BF_REGION_SIZE)

struct qcom_camss_stats {
	uint32_t version;
	uint32_t sequence;
	uint64_t timestamp;
	uint32_t awb_bg_regions;
	uint32_t bhist_bins;
	uint32_t bf_regions;
	uint32_t reserved;
	uint64_t awb_bg;
	uint64_t bhist;
	uint64_t bf;
	uint32_t flags;
	uint32_t exposure_lines;
	uint32_t analogue_gain;
	uint32_t reserved1;
};

#define QCOM_CAMSS_PDAF_VERSION 1

struct qcom_camss_pdaf_buf {
	uint32_t version;
	uint32_t sequence;
	uint64_t timestamp;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t offset_y;
	uint32_t copy_lines;
	uint32_t reserved;
	uint64_t data;
};

#define VIDIOC_QCOM_CAMSS_GET_STATS \
	_IOWR('V', BASE_VIDIOC_PRIVATE + 0, struct qcom_camss_stats)
#define VIDIOC_QCOM_CAMSS_GET_FRAME_SEQUENCE \
	_IOR('V', BASE_VIDIOC_PRIVATE + 1, uint32_t)
#define VIDIOC_QCOM_CAMSS_GET_REQUEST_SEQUENCE \
	_IOR('V', BASE_VIDIOC_PRIVATE + 2, uint32_t)
#define VIDIOC_QCOM_CAMSS_GET_PDAF \
	_IOWR('V', BASE_VIDIOC_PRIVATE + 3, struct qcom_camss_pdaf_buf)
#define V4L2_CID_QCOM_CAMSS_IFE_CONFIG \
	(V4L2_CID_USER_BASE + 0x1250 + 0)

#endif /* __LIBCAMERA_QCOM_CAMSS_H__ */
