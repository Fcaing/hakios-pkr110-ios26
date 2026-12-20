#ifndef _ANNIBALE_MODEM_POLL_INC_
#define _ANNIBALE_MODEM_POLL_INC_

/*
 * The kernel's own QMI clients of the modem: the first queries once each service is online, the LOC
 * registration and the bounded LOC probe. With bb=1 CommCenter's clients own UIM, DMS, NAS, WDS and WMS
 * through the baseband bridge: here only LOC is asked, and the operating mode is read (never set) once
 * DMS is online and on each "poll" written to /dev/annibale-modem.
 *
 * Included by bsd/dev/annibale/annibale_modem.c, which polls it every 20 ticks under modem_lock.
 */

static void
modem_qmi_poll_services(void)
{
	if (qmi_slots[SLOT_DPM].online && !dpm_auto_opened && annibale_ipa_is_qmi_ready()) {
		/* TLV 0x11 hw_data_port_list: count=1, ep=(4,1), rx_ep=2, tx_ep=24 */
		static const uint8_t dpm_tlvs[20] = {
			0x11, 17, 0, 1,
			0x04, 0, 0, 0,
			0x01, 0, 0, 0,
			0x02, 0, 0, 0,
			0x18, 0, 0, 0,
		};
		int derr = modem_qmi_send(SLOT_DPM, QMI_DPM_OPEN_PORT, dpm_tlvs, sizeof(dpm_tlvs));
		if (derr == 0) {
			dpm_auto_opened = true;
		}
		printf("annibale-modem: auto DPM OPEN_PORT(4,1,rx=2,tx=24) sent (err=%d)\n", derr);
	}
	if (modem_bb_arg == 0) {
		if (dpm_port_ready && qmi_slots[SLOT_WDA].online && !wda_auto_sent) {
			static const uint8_t wda_tlvs[] = {
				0x11, 0x04, 0x00, 0x02, 0x00, 0x00, 0x00, /* link_prot = RAW_IP (2) */
				0x12, 0x04, 0x00, 0x05, 0x00, 0x00, 0x00, /* ul_agg = QMAP (5) */
				0x13, 0x04, 0x00, 0x05, 0x00, 0x00, 0x00, /* dl_agg = QMAP (5) */
				0x15, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, /* dl_max_datagrams = 1 */
				0x16, 0x04, 0x00, 0x00, 0x08, 0x00, 0x00, /* dl_max_size = 2048 */
				0x17, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, /* ep=(4,1) */
			};
			int werr = modem_qmi_send(SLOT_WDA, QMI_WDA_SET_DATA_FORMAT, wda_tlvs, sizeof(wda_tlvs));
			if (werr == 0) {
				wda_auto_sent = true;
			}
			printf("annibale-modem: auto WDA SET_DATA_FORMAT(4,1,QMAP) sent (err=%d)\n", werr);
		}
		if (wda_auto_ok && qmi_slots[SLOT_WDS].online && !wds_auto_bound) {
			static const uint8_t bind_tlvs[] = {
				0x10, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
				0x11, 0x01, 0x00, 0x01,
			};
			int berr = modem_qmi_send(SLOT_WDS, QMI_WDS_BIND_MUX_DATA_PORT, bind_tlvs, sizeof(bind_tlvs));
			if (berr == 0) {
				wds_auto_bound = true;
				wds_auto_tries = 1u;
			}
			printf("annibale-modem: auto WDS BIND_MUX(4,1,mux=1) sent (err=%d)\n", berr);
		}
		if (wds_auto_bound_ok && wds_pkt_handle == 0u && wds_auto_retry_at != 0u &&
		    modem_tick >= wds_auto_retry_at && wds_auto_tries < 15u) {
			static const uint8_t start_tlvs[] = { 0x19, 0x01, 0x00, 0x04 };
			wds_auto_retry_at = 0u;
			wds_auto_tries++;
			int serr = modem_qmi_send(SLOT_WDS, QMI_WDS_START_NET_IF, start_tlvs, sizeof(start_tlvs));
			printf("annibale-modem: auto WDS START_NET_IF retry #%u sent (err=%d)\n", wds_auto_tries, serr);
		}
	}
	if (qmi_slots[SLOT_IMSS].online && imss_q_step < 5u &&
	    (imss_q_step == 0u || modem_tick >= imss_q_tick)) {
		if (imss_q_step == 0u || imss_q_step == 2u) {
			uint32_t sub_type = (imss_q_step == 0u) ? 0u : 1u;
			uint8_t btlv[7] = { 0x01u, 0x04u, 0x00u, (uint8_t)sub_type, 0u, 0u, 0u };
			int berr = modem_qmi_send(SLOT_IMSS, QMI_IMSS_BIND_SUB, btlv, sizeof(btlv));
			printf("annibale-modem: IMSS BIND_SUB(%u) tx err=%d\n", sub_type, berr);
			imss_q_step = (uint8_t)(imss_q_step + 1u);
			imss_q_tick = modem_tick + 25u;
		} else if (imss_q_step == 1u || imss_q_step == 3u) {
			static const uint8_t stlv[8] = { 0x10u, 0x01u, 0x00u, 0x01u, 0x18u, 0x01u, 0x00u, 0x00u };
			int serr = modem_qmi_send(SLOT_IMSS, QMI_IMSS_SET_SVC_ENABLE, stlv, sizeof(stlv));
			printf("annibale-modem: IMSS SET_SVC_ENABLE(volte=1,ims=0) step=%u tx err=%d\n",
			    (unsigned)imss_q_step, serr);
			imss_q_step = (uint8_t)(imss_q_step + 1u);
			imss_q_tick = modem_tick + 25u;
		} else if (imss_q_step == 4u) {
			imss_q_step = 5u;
			printf("annibale-modem: IMSS sub0+sub1 quiesce complete\n");
		}
	}
	if (modem_bb_arg != 0) {
		if (qmi_slots[SLOT_DMS].online && !qmi_slots[SLOT_DMS].queried &&
		    modem_qmi_send(SLOT_DMS, QMI_DMS_GET_OPERATING_MODE, NULL, 0) == 0) {
			qmi_slots[SLOT_DMS].queried = true;
		}
		if (wds_pkt_handle != 0u && modem_status.reg_state == 0 && !bb_nas_queried) {
			bb_nas_queried = true;
			if (qmi_slots[SLOT_UIM].online) {
				(void)modem_qmi_send(SLOT_UIM, QMI_UIM_GET_CARD_STATUS, NULL, 0);
			}
			if (qmi_slots[SLOT_NAS].online) {
				(void)modem_qmi_send(SLOT_NAS, QMI_NAS_GET_SERVING_SYSTEM, NULL, 0);
				(void)modem_qmi_send(SLOT_NAS, QMI_NAS_GET_SYS_INFO, NULL, 0);
				(void)modem_qmi_send(SLOT_NAS, QMI_NAS_GET_SIG_INFO, NULL, 0);
			}
		}
		goto loc;       /* the bridge's clients own these services */
	}
	if (qmi_slots[SLOT_UIM].online && !qmi_slots[SLOT_UIM].queried) {
		static const uint8_t uim_ev_tlvs[] = { 0x01, 0x04, 0x00, 0x11, 0x00, 0x00, 0x00 };
		(void)modem_qmi_send(SLOT_UIM, QMI_UIM_EVENT_REG, uim_ev_tlvs, sizeof(uim_ev_tlvs));
		(void)modem_qmi_send(SLOT_UIM, QMI_UIM_GET_SLOTS_STATUS, NULL, 0);
		if (modem_qmi_send(SLOT_UIM, QMI_UIM_GET_CARD_STATUS, NULL, 0) == 0) {
			qmi_slots[SLOT_UIM].queried = true;
		}
	}
	if (qmi_slots[SLOT_DMS].online && !qmi_slots[SLOT_DMS].queried &&
	    modem_tick >= dms_retry_at_tick &&
	    modem_qmi_send(SLOT_DMS, QMI_DMS_GET_OPERATING_MODE, NULL, 0) == 0) {
		qmi_slots[SLOT_DMS].queried = true;
	}
	if (qmi_slots[SLOT_NAS].online && !qmi_slots[SLOT_NAS].queried &&
	    modem_qmi_send(SLOT_NAS, QMI_NAS_GET_SERVING_SYSTEM, NULL, 0) == 0) {
		qmi_slots[SLOT_NAS].queried = true;
		modem_qmi_send(SLOT_NAS, QMI_NAS_GET_SIG_INFO, NULL, 0);
	}
	if (qmi_slots[SLOT_WDS].online && !qmi_slots[SLOT_WDS].queried &&
	    modem_status.reg_state == 1 && wds_data_wanted) {
		static const uint8_t start_tlvs[] = { 0x19, 0x01, 0x00, 0x04 };
		static const uint8_t rt_tlvs[] = { 0x10, 0x04, 0x00, 0x10, 0x23, 0x00, 0x00 };

		if (modem_qmi_send(SLOT_WDS, QMI_WDS_START_NET_IF, start_tlvs, sizeof(start_tlvs)) == 0) {
			qmi_slots[SLOT_WDS].queried = true;
			modem_qmi_send(SLOT_WDS, QMI_WDS_GET_RUNTIME_SETTINGS, rt_tlvs, sizeof(rt_tlvs));
		}
	}
	if (qmi_slots[SLOT_WMS].online && !qmi_slots[SLOT_WMS].queried) {
		static const uint8_t wms_tlvs[] = { 0x10, 0x01, 0x00, 0x01 };
		if (modem_qmi_send(SLOT_WMS, QMI_WMS_EVENT_REPORT, wms_tlvs, sizeof(wms_tlvs)) == 0) {
			qmi_slots[SLOT_WMS].queried = true;
		}
	}
loc:
	if (qmi_slots[SLOT_LOC].online && !qmi_slots[SLOT_LOC].queried) {
		static const uint8_t loc_fields_tlvs[] = { 0x01, 0x02, 0x00, 0x21, 0x00 };
		static const uint8_t loc_rev_tlvs[] = { 0x01, 0x04, 0x00, 0x02, 0x00, 0x00, 0x00 };
		(void)modem_qmi_send(SLOT_LOC, QMI_LOC_GET_SUPPORTED_MSGS, NULL, 0);
		(void)modem_qmi_send(SLOT_LOC, QMI_LOC_GET_SUPPORTED_FIELDS, loc_fields_tlvs, sizeof(loc_fields_tlvs));
		if (modem_qmi_send(SLOT_LOC, QMI_LOC_INFORM_CLIENT_REV, loc_rev_tlvs, sizeof(loc_rev_tlvs)) == 0) {
			qmi_slots[SLOT_LOC].queried = true;
			printf("annibale-modem: QMI LOC querying msgs/fields(0x21) + INFORM_CLIENT_REV=2\n");
		}
	}
	if (qmi_slots[SLOT_LOC].online && loc_reg_ok && !loc_probe_started) {
		if (modem_qmi_send(SLOT_LOC, QMI_LOC_START, loc_start_tlvs, sizeof(loc_start_tlvs)) == 0) {
			loc_probe_started = true;
			loc_stop_tick = modem_tick + 600u;
			printf("annibale-modem: QMI LOC probe START (15s bounded)\n");
		}
	}
}

#endif /* _ANNIBALE_MODEM_POLL_INC_ */
