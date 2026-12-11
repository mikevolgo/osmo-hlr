/* osmo-demo-euse: An External USSD Entity (EUSE) for demo purpose */
/* (C) 2018 by Harald Welte <laforge@gnumonks.org>
 *
 * All Rights Reserved
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */
/*
 * This program illustrates how to implement an external USSD application using
 * the existing osmocom libraries, particularly libosmocore, libosmogsm and
 * libosmo-gsup-client.
 *
 * In addition to the original single-request demo, this version implements a
 * small interactive menu on *123#.  Other USSD requests retain the original
 * one-shot echo behaviour.
 */
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>

#include <osmocom/core/msgb.h>
#include <osmocom/core/select.h>
#include <osmocom/core/application.h>
#include <osmocom/core/utils.h>
#include <osmocom/core/logging.h>
#include <osmocom/core/talloc.h>
#include <osmocom/core/timer.h>

#include <osmocom/gsm/gsup.h>
#include <osmocom/gsm/gsm0480.h>
#include <osmocom/gsm/protocol/gsm_04_80.h>

#include <osmocom/gsupclient/gsup_client.h>
#include <osmocom/hlr/logging.h>

#define EUSE_SESSION_TIMEOUT 120
#define EUSE_MAX_SESSIONS 256

static struct osmo_gsup_client *g_gc;
static void *g_ctx;

enum euse_menu_state {
	EUSE_MENU_MAIN,
	EUSE_MENU_ACCOUNT,
	EUSE_MENU_SERVICES,
};

struct euse_session {
	struct euse_session *next;
	char imsi[OSMO_IMSI_BUF_SIZE];
	uint32_t session_id;
	enum euse_menu_state menu_state;
	struct osmo_timer_list timer;
};

static struct euse_session *g_sessions;

static struct euse_session *session_find(const char *imsi, uint32_t session_id)
{
	struct euse_session *session;

	for (session = g_sessions; session; session = session->next) {
		if (session->session_id == session_id && !strcmp(session->imsi, imsi))
			return session;
	}
	return NULL;
}

static void session_remove(struct euse_session *session)
{
	struct euse_session **pp;

	if (!session)
		return;

	osmo_timer_del(&session->timer);
	for (pp = &g_sessions; *pp; pp = &(*pp)->next) {
		if (*pp == session) {
			*pp = session->next;
			break;
		}
	}
	LOGP(DMAIN, LOGL_DEBUG, "Removing USSD session %s/0x%08x\n",
	     session->imsi, session->session_id);
	talloc_free(session);
}

static void session_timeout_cb(void *data)
{
	struct euse_session *session = data;

	LOGP(DMAIN, LOGL_NOTICE, "USSD session %s/0x%08x timed out\n",
	     session->imsi, session->session_id);
	session_remove(session);
}

static struct euse_session *session_create(const char *imsi, uint32_t session_id)
{
	struct euse_session *session;
	unsigned int count = 0;
	struct euse_session *it;

	for (it = g_sessions; it; it = it->next)
		count++;
	if (count >= EUSE_MAX_SESSIONS) {
		LOGP(DMAIN, LOGL_NOTICE, "Maximum number of USSD sessions (%u) reached\n",
		     EUSE_MAX_SESSIONS);
		return NULL;
	}

	session = talloc_zero(g_ctx, struct euse_session);
	if (!session)
		return NULL;
