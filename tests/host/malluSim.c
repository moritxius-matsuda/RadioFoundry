// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 DF5LC (mallu)
// The mallu front end (core/ui/ui_mallu.c, CONFIG_UI_MALLU) in the UI simulator: each scene is a key script on the
// DM-1701's panel, rendered to a PNG. It fails when a script fails (a key the map lacks, a screen that isn't reached).
//
//   ./malluSim [DIR]	PNGs into DIR (default out/mallu)
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "sim/ui_sim.h"
#include "ui/ui_nav.h"
#include "ui/ui_app.h"
#include "ui/ui_svc.h"
#include "settings/settings.h"

// What the simulator reads of RadioFoundry's own front end, which this build leaves out
ui_state_t ui_st;
const radio_view_t *ui_view(void) { return sim_view(); }
void ui_push(uint8_t scr, uint16_t arg) { (void)scr; (void)arg; }
void ui_apply_setting(uint8_t id, int32_t v) { (void)id; (void)v; }
// The firmware's (ui_svc_storage.c, core/input) that the simulator has no stand-in for
bool ui_svc_id_profile_get(uint8_t slot, uint32_t *id, char call[CODEPLUG_RADIO_NAME_LEN + 1])
{
	*id = slot == 0 ? 2621234u : 0u;
	snprintf(call, CODEPLUG_RADIO_NAME_LEN + 1, "%s", slot == 0 ? "DL1ABC" : "");
	return true;
}
bool ui_svc_id_profile_use(uint32_t id, const char *call) { (void)id; (void)call; return true; }
uint32_t input_idle_ms(void) { return 0; }
// The settings store (core/settings), which the simulator leaves out: a record in RAM
static settings_t sim_settings;
uint32_t settings_read_field(size_t offset, size_t size)
{
	uint32_t v = 0;
	if (offset + size <= sizeof sim_settings && size <= sizeof v)
		memcpy(&v, (const uint8_t *)&sim_settings + offset, size);
	return v;
}
settings_t *settings_begin(void) { return &sim_settings; }
void settings_end(uint32_t now_ms) { (void)now_ms; }
// The radio core's settings and the 1750 Hz burst, which the simulated radio leaves out
static radio_settings_t sim_rs = { .vox_level = 5 };
void radio_get_settings(radio_settings_t *s) { *s = sim_rs; }
void radio_set_settings(const radio_settings_t *s) { sim_rs = *s; }
void radio_req_tone_burst(bool on, uint32_t max_ms) { (void)on; (void)max_ms; }
#if CONFIG_APRS
// The K5 SMS engine's counters (Settings > System > Data RX)
#include "aprs/k5sms.h"
void k5sms_get_view(k5sms_view_t *v) { memset(v, 0, sizeof *v); v->rx_packets = 3; v->rx_msgs = 2; v->rx_bad = 1; }
#endif

#if CONFIG_PACKET
// Packet radio without the APRS engine: a connect is answered at once, with a node's greeting
#include "aprs/packet.h"
#include "aprs/ax25link.h"

static struct {
	packet_view_t v;
	const char *rx;
} pk;

bool packet_connect(const char *call, const char *via, uint32_t now_ms)
{
	(void)via;
	pk.v.state = AX25L_CONNECTED;
	snprintf(pk.v.peer, sizeof pk.v.peer, "%s", call);
	pk.v.event = AX25L_EV_CONNECTED;
	pk.v.events++;
	pk.v.last_ms = now_ms;
	pk.rx = "*** Connected to node\rWelcome to the packet node.\rType HELP for the commands.\r=>";
	return true;
}

void packet_disconnect(uint32_t now_ms)
{
	pk.v.state = AX25L_FREE;
	pk.v.event = AX25L_EV_DISCONNECTED;
	pk.v.events++;
	pk.v.last_ms = now_ms;
}

bool packet_send_line(const char *text, uint32_t now_ms)
{
	(void)text;
	(void)now_ms;
	return pk.v.state == AX25L_CONNECTED;
}

size_t packet_read(char *out, size_t max)
{
	size_t n = 0;
	while (pk.rx != NULL && *pk.rx && n < max) {
		out[n++] = *pk.rx == '\r' ? '\n' : *pk.rx;
		pk.rx++;
	}
	return n;
}

void packet_view(packet_view_t *v) { *v = pk.v; }
void packet_set_channel(bool ok, bool terminal) { (void)ok; pk.v.wants_air = terminal; }
#endif

static const struct { const char *name, *script, *screen; } scenes[] = {
	{ "01-splash", "splash", NULL },
	{ "02-main-fm", "", "home" },
	{ "03-main-dmr", "up up", "home" },
	{ "04-main-dmr-call", "up up rx:2621234,262,g,DL1ABC_Moritz", "home" },
	{ "05-main-f", "ctx", "home" },
	{ "06-main-tg-entry", "up up user4 2 6 2 3", "home" },
	{ "07-launcher", "ok", "launcher" },
	{ "08-launcher-3", "ok down down", "launcher" },
	{ "09-settings", "long:ok", "settings" },
	{ "10-settings-repeater", "long:ok ok", "settings" },
	{ "11-settings-dmr", "up up long:ok down down down down ok", "settings" },
	{ "12-settings-value", "long:ok down down ok down ok", "settings" },
	{ "13-sms", "ok ok", "sms" },
	{ "14-popup", "msg:2621234,Hello_from_the_K5_world", "home" },
	{ "15-inbox", "msg:2621234,Hello_from_the_K5_world msg:2629999,Second_one back ok ok down ok", "inbox" },
	{ "16-read", "msg:2621234,Hello_from_the_K5_world,_this_is_a_longer_text_to_wrap back ok ok down ok ok", "message" },
	{ "17-write", "ok ok ok 2 6 2 1 2 3 4 ok 4 4 3 3 5 5 5 5 5 5 6 6 6", "write" },
	{ "18-contacts", "ok 3", "contacts" },
	{ "19-zones", "ok 4", "zones" },
	{ "20-channels", "ok 5", "channels" },
	{ "21-locked", "ctx ctx", "home" },
	{ "22-alert", "alert:2621234,DL1ABC", "home" },
	{ "23-quad-scan", "long:quick wait:600", "home" },
	{ "24-vfo", "user1", "home" },
	{ "25-freq-search", "ok 6 wait:300", "freq-search" },
	{ "26-pager", "ok 7", "pager" },
	{ "27-settings-pager", "long:ok down down down down down down down down ok", "settings" },
	{ "28-launcher-end", "ok up", "launcher" },
	{ "29-packet", "ok 9 3 2 2 ctx ctx 0 ctx 2 2 2", "packet" },
	{ "30-packet-session", "ok 9 3 2 2 ctx ctx 0 ctx 2 2 2 ok wait:200 4 4 3 3 5 5 5 7", "packet" },
	{ "31-internet", "ok 8", "internet" },
	{ "32-internet-info", "ok 8 ok", "internet" },
	{ "33-internet-input", "ok 8 ok ok 6 6 6 8 8 6 6 2 2 2", "internet" },
	{ "34-contacts-hold", "long:ctx", "contacts" },
	{ "35-unlocked", "ctx ctx wait:700 ctx ctx", "home" },
	{ "36-f-hold-digit", "user1 long:8", "home" },
	{ "37-settings-system", "long:ok up ok", "settings" },
	{ "38-settings-radio", "long:ok down down ok", "settings" },
};

int main(int argc, char **argv)
{
	const char *dir = argc > 1 ? argv[1] : "out/mallu";
	mkdir("out", 0755);
	mkdir(dir, 0755);
	const sim_geom_t *g = sim_geom_find("160x120i5");
	if (g == NULL) {
		fprintf(stderr, "no 160x120i5 geometry\n");
		return 1;
	}
	int fails = 0;
	for (size_t i = 0; i < sizeof scenes / sizeof scenes[0]; i++) {
		char err[256] = "", path[512];
		sim_reset(g, SIM_MAP_K);
		ui_svc_setting_set(UI_SET_DUAL_B, 5);	// pane B: channel 5
		ui_app_init();
		(void)sim_run("wait:20", err, sizeof err);	// a tick: the panes read the radio
		if (!sim_run(scenes[i].script, err, sizeof err)) {
			fprintf(stderr, "%s: %s\n", scenes[i].name, err);
			fails++;
			continue;
		}
		ui_app_status_t st;
		ui_app_status(&st);
		if (scenes[i].screen != NULL && strcmp(st.screen, scenes[i].screen) != 0) {
			fprintf(stderr, "%s: screen %s, expected %s\n", scenes[i].name, st.screen, scenes[i].screen);
			fails++;
		}
		if (strcmp(scenes[i].name, "01-splash") != 0)
			ui_app_draw();
		snprintf(path, sizeof path, "%s/%s.png", dir, scenes[i].name);
		if (!sim_save_png(path, 3)) {
			fprintf(stderr, "%s: can't write %s\n", scenes[i].name, path);
			fails++;
		}
	}
	printf("malluSim: %zu scenes, %d failed\n", sizeof scenes / sizeof scenes[0], fails);
	return fails != 0;
}
