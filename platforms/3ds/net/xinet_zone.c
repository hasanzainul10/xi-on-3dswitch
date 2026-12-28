/*
 * The zone protocol (UDP), as the game speaks it to a LandSandBoat map
 * server (src/map/map_networking.cpp):
 *
 *   - A packet is a 28-byte header (our packet's number, the server's last
 *     one we took, the time) and a run of messages, each a 9-bit type, its
 *     size in words and the number of the packet it first went out in.
 *   - The login (0x00A) goes in the clear, its MD5 after it. Everything
 *     else is compressed (Huffman), followed by its size in bits and an
 *     MD5, and enciphered with the zone key's Blowfish.
 *   - A message goes again in each packet until the server's header says
 *     it took the packet the message first went in.
 *
 * The server's replies tell where we are (0x00A) and who else is there:
 * other players (0x00D) with their race and equipment.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xinet.h"
#include "xinet_sock.h"

#define HDR 28
#define MAX_PACKET 1400
/* what one read takes: a packet larger than this would be lost */
#define RECV_MOST 4096
/*
 * How often we send our position. The server sends what it has for us
 * only when we send, so this is also how often the others move. The
 * game sends about every 430 ms, standing or running: this is more, for
 * smoother movement, but not each frame.
 */
#define SEND_EVERY_MS 100
/* with nothing from the server this long, the zone is gone */
#define SILENCE_MS 15000
/*
 * the offline server inside this app (local.h) loads a zone as the
 * character comes, which takes the 3DS seconds: its first answer may be
 * this late
 */
#define LOCAL_FIRST_MS 120000
/*
 * the same server loads the next zone for a zone change before it
 * answers again, which took 20 s of the 3DS's time
 */
#define LOCAL_SILENCE_MS 90000

static uint16_t rd16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t rd32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static float rdf(const uint8_t *p)
{
	uint32_t v = rd32(p);
	float f;

	memcpy(&f, &v, 4);
	return f;
}

static void wr16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t *p, uint32_t v)
{
	for (int i = 0; i < 4; ++i)
		p[i] = (uint8_t)(v >> (8 * i));
}

static void wrf(uint8_t *p, float f)
{
	uint32_t v;

	memcpy(&v, &f, 4);
	wr32(p, v);
}

/* a message's header: its type, its size in words, the packet it is in */
static void message(uint8_t *p, uint16_t type, size_t size, uint16_t sync)
{
	wr16(p, (uint16_t)(type | (size / 4) << 9));
	wr16(p + 2, sync);
}

static void header(struct xi_zone *z, uint8_t *p)
{
	memset(p, 0, HDR);
	wr16(p, z->sent);
	wr16(p + 2, z->got);
	wr32(p + 8, (uint32_t)(xi_ms() / 1000));
}

/* the login (0x00A), in the clear */
static int send_login(struct xi_zone *z)
{
	const struct xi_login *l = z->login;
	const struct xi_character *c = NULL;
	uint8_t p[HDR + 92 + 16], *b = p + HDR;
	uint8_t sum = 0;

	for (int i = 0; i < l->ncharacters; ++i)
		if (l->characters[i].id == l->character)
			c = &l->characters[i];
	z->sent = 1;
	header(z, p);
	memset(b, 0, 92);
	/*
	 * its sync is its packet's number: the server acts on a message only
	 * when that is past the last packet of ours it took (none yet)
	 */
	message(b, 0x00A, 92, z->sent);
	wr32(b + 12, l->character);
	if (c) {
		wr16(b + 16, (uint16_t)(c->look[0] | c->race << 8));
		for (int k = 1; k < 9; ++k)
			wr16(b + 16 + 2 * k, c->look[k]);
		memcpy(b + 34, c->name, 15);
	}
	wr16(b + 88, 1); /* the client's language: English */
	/* LoginPacketCheck: the bytes from +8 to the end, added */
	for (int i = 8; i < 92; ++i)
		sum += b[i];
	b[4] = sum;
	xi_md5(b, 92, b + 92);
	return xi_udp_send(z->sock, p, sizeof(p));
}

/*
 * The queue of messages not yet taken by the server: each with the number
 * of the packet it first went in.
 */
static struct {
	uint8_t data[256];
	size_t size;
	uint16_t sync; /* 0 until it first goes */
} g_queue[16];
static int g_queued;

static void queue(const uint8_t *m, size_t size)
{
	if (g_queued == 16 || size > sizeof(g_queue[0].data))
		return;
	memcpy(g_queue[g_queued].data, m, size);
	g_queue[g_queued].size = size;
	g_queue[g_queued].sync = 0;
	++g_queued;
}

/* the messages the server took (its header's acknowledgement) dropped */
static void taken(uint16_t ack)
{
	int k = 0;

	for (int i = 0; i < g_queued; ++i)
		if (!g_queue[i].sync || (int16_t)(g_queue[i].sync - ack) > 0)
			g_queue[k++] = g_queue[i];
	g_queued = k;
}

static int send_packet(struct xi_zone *z)
{
	uint8_t body[MAX_PACKET], p[MAX_PACKET + 64], pos[32];
	size_t n = 0, len;
	uint32_t nbits;

	++z->sent;
	/*
	 * our position, each time once the server has said where we are;
	 * before, the packet only acknowledges the server's
	 */
	if (z->logged_in) {
		memset(pos, 0, sizeof(pos));
		message(pos, 0x015, sizeof(pos), z->sent);
		wrf(pos + 4, z->pos[0]);
		wrf(pos + 8, z->pos[1]);
		wrf(pos + 12, z->pos[2]);
		pos[20] = (uint8_t)(int)(z->yaw * 256.0f / 6.2831853f);
		wr32(pos + 24, (uint32_t)(xi_ms() / 1000));
		memcpy(body, pos, sizeof(pos));
		n = sizeof(pos);
	}
	for (int i = 0; i < g_queued && n + g_queue[i].size < 700; ++i) {
		if (!g_queue[i].sync)
			g_queue[i].sync = z->sent;
		memcpy(body + n, g_queue[i].data, g_queue[i].size);
		wr16(body + n + 2, g_queue[i].sync);
		n += g_queue[i].size;
	}
	header(z, p);
	len = xi_huffman_encode(z->huffman, body, n, p + HDR, MAX_PACKET,
				&nbits);
	if (!len)
		return 0;
	wr32(p + HDR + len, nbits);
	xi_md5(p + HDR, len + 4, p + HDR + len + 4);
	len += 4 + 16;
	xi_blowfish_run(&z->cipher, p + HDR, (len / 4) & ~(size_t)1, 1);
	z->last_send_ms = xi_ms();
	return xi_udp_send(z->sock, p, HDR + len);
}

/*
 * A player's status. LandSandBoat says 3 (dead) for one it is sending to
 * another zone when an event ends there, with HP left: they stand.
 */
static uint8_t player_status(uint8_t status, uint8_t hpp)
{
	return status == 3 && hpp ? 0 : status;
}

static void read_login(struct xi_zone *z, const uint8_t *m, size_t n)
{
	if (n < 0x34)
		return;
	z->self_index = rd16(m + 8);
	z->yaw = (float)(int8_t)m[11] * 6.2831853f / 256.0f;
	z->pos[0] = rdf(m + 12);
	z->pos[1] = rdf(m + 16);
	z->pos[2] = rdf(m + 20);
	z->speed = m[28];
	z->speed_base = m[29];
	z->hpp = m[30];
	z->status = player_status(m[31], m[30]);
	z->zone = (uint16_t)rd32(m + 0x30);
	if (n >= 0x40) {
		z->vana_seconds = rd32(m + 0x3C);
		z->vana_ms = xi_ms();
	}
	if (n >= 0x60)
		for (int i = 0; i < 5; ++i)
			z->music[i] = rd16(m + 0x56 + 2 * i);
	if (n >= 0x6A)
		z->weather = rd16(m + 0x68);
	z->in_mog_house = n >= 0x84 && rd32(m + 0x80) == 1;
	z->mog_room = z->in_mog_house && n >= 0xAC ? rd16(m + 0xAA) : 0;
	z->mog_upstairs = z->in_mog_house && n >= 0xAF && m[0xA8] == 2;
	z->mog_exit = z->in_mog_house && n >= 0xAF ? m[0xAE] : 0;
	/* EventNum (+0x62) 0: the zone-in plays no event */
	z->zonein_event = n >= 0x66 && rd16(m + 0x62) ? rd16(m + 0x64) : 0;
	/* event 0 is one too: a new character's opening scene */
	if (n >= 0x66 && rd16(m + 0x62)) {
		/*
		 * the event the zone-in plays (LandSandBoat's onZoneIn: an
		 * arrival, a Mog House's), ours as the actor, run as 0x032's:
		 * the server holds us in it till it ends
		 */
		memset(&z->event, 0, sizeof(z->event));
		z->event.npc = z->login->character;
		z->event.index = z->self_index;
		z->event.zone = rd16(m + 0x62);
		z->event.id = z->zonein_event;
		++z->events;
	}
	++z->zone_ins;
	if (!z->logged_in) {
		uint8_t ok[12], ask[8];

		/* the zone is loaded (0x00C) */
		memset(ok, 0, sizeof(ok));
		message(ok, 0x00C, sizeof(ok), 0);
		queue(ok, sizeof(ok));
		/*
		 * and what we are (0x061): the server answers with our stats
		 * (0x061) and our HP, MP and TP (0x0DF), and otherwise sends
		 * them only as they change (charutils::SendLocalPlayerPackets)
		 */
		memset(ask, 0, sizeof(ask));
		message(ask, 0x061, sizeof(ask), 0);
		queue(ask, sizeof(ask));
		/*
		 * and how the regions stand (0x05A, its header alone): the
		 * server sends 0x05E
		 */
		memset(ask, 0, sizeof(ask));
		message(ask, 0x05A, 4, 0);
		queue(ask, 4);
	}
	/* in the Mog House, as the game asks for its Moogle */
	if (z->in_mog_house)
		xi_zone_act(z, rd32(m + 4), z->self_index, XI_RES_READY);
	/* Unity chat, as the client says at each zone-in (0x10095420) */
	xi_zone_unity_chat(z, z->unity_chat_on);
	z->logged_in = 1;
}

/*
 * An entity updated that we have no model for: its first update, which
 * carries it, was missed. It is asked for again (0x016), as the game
 * does, every ASK_MS and ASKS times at most, for one whose model is
 * none at all.
 */
#define ASK_MS 5000
#define ASKS 2
static void ask_entity(struct xi_zone *z, uint16_t index)
{
	struct xi_entity *e;
	uint8_t m[8];
	uint64_t now = xi_ms();

	if (index >= XI_ENTITIES || index == z->self_index)
		return;
	e = &z->entity[index];
	if (e->asked_id != e->id) {
		e->asked_id = e->id;
		e->asks = 0;
		e->asked = 0;
	}
	if (!e->seen || e->hidden || e->asks >= ASKS ||
	    (e->kind != XI_NONE && !(e->kind == XI_MODEL && !e->model)) ||
	    (e->asked && now - e->asked < ASK_MS))
		return;
	e->asked = now;
	++e->asks;
	memset(m, 0, sizeof(m));
	message(m, 0x016, sizeof(m), 0);
	wr16(m + 4, index);
	queue(m, sizeof(m));
}

void xi_zone_entity(struct xi_zone *z, uint32_t id)
{
	/* an NPC's id ends in its index */
	uint16_t index = id & 0xFFF;
	const struct xi_entity *e;
	uint8_t m[8];

	if (index >= XI_ENTITIES || index == z->self_index)
		return;
	e = &z->entity[index];
	if (e->seen && e->id == id && e->kind != XI_NONE)
		return;
	memset(m, 0, sizeof(m));
	message(m, 0x016, sizeof(m), 0);
	wr16(m + 4, index);
	queue(m, sizeof(m));
}

/*
 * An entity's own scheduler run (0x038, LandSandBoat's
 * GP_SERV_COMMAND_SCHEDULOR): its id +4, a target's +8, the scheduler's
 * four letters +0x0C, its index +0x10. "kesu" fades it out and away:
 * hidden here, as the server lets it go after. The others (casting,
 * "hitl", a script's own) play models' motions not drawn here.
 */
static void read_scheduler(struct xi_zone *z, const uint8_t *m, size_t n)
{
	uint16_t index;

	if (n < 0x14)
		return;
	index = rd16(m + 0x10);
	if (index < XI_ENTITIES && !memcmp(m + 0x0C, "kesu", 4) &&
	    z->entity[index].id == rd32(m + 4))
		z->entity[index].hidden = 1;
}

/* another player (0x00D, XiPackets world/server/0x000D) */
/*
 * The head 0x00D and 0x00E share (GP_SERV_POS_HEAD): the place when
 * SendFlg's Position is set, the HideFlag when its General is
 */
static void read_head(struct xi_entity *e, const uint8_t *m)
{
	uint8_t flags = m[10];

	if (flags & 0x01) {
		e->yaw = m[11] * 6.2831853f / 256.0f;
		e->pos[0] = rdf(m + 12);
		e->pos[1] = rdf(m + 16);
		e->pos[2] = rdf(m + 20);
		e->speed = m[28];
		e->speed_base = m[29];
	}
	if (flags & 0x04) {
		e->hpp = m[30];
		e->status = m[31];
		e->monster = m[32] & 1;
		e->hidden = (m[32] >> 1) & 1;
		e->bazaar = m[35] >> 7;
	}
}

/*
 * The name at off, as much as the update holds: the server sizes it to
 * the name, so a short one ends the update before 15 bytes
 */
static void read_name(struct xi_entity *e, const uint8_t *m, size_t n,
		      size_t off)
{
	size_t len = n > off ? n - off : 0;

	if (len > 15)
		len = 15;
	memcpy(e->name, m + off, len);
	e->name[len] = 0;
}

/* a trust's id is an NPC's: players' are lower */
#define TRUST_FIRST 0x01000000u

#define TRUST_ALL 0xFFFFFFFFu

/*
 * A trust leaves the party when its entity despawns, as the party list
 * (0x0C8) may leave trusts out while they stay (read_group). TRUST_ALL
 * drops every one.
 */
static void drop_trust(struct xi_zone *z, uint32_t id)
{
	int kept = 0;

	if (id < TRUST_FIRST)
		return;
	for (int i = 0; i < z->nmembers; ++i)
		if (z->member[i].id < TRUST_FIRST ||
		    (id != TRUST_ALL && z->member[i].id != id))
			z->member[kept++] = z->member[i];
	z->nmembers = kept;
}

/*
 * An NPC or monster (0x00E, XiPackets world/server/0x000E): after the
 * head, its SubKind (3 bits at +48), then for SubKind 1 the Look it
 * wears, for 0 its model. They are read when SendFlg's Model is set, and
 * until an entity has them: LandSandBoat's monster updates carry the
 * model without setting Model.
 */
static void read_npc(struct xi_zone *z, const uint8_t *m, size_t n)
{
	uint16_t index = rd16(m + 8);
	uint8_t flags = m[10], sub;
	struct xi_entity *e;
	int fresh;

	if (n < 52 || index >= XI_ENTITIES)
		return;
	e = &z->entity[index];
	if (flags & 0x20) {
		drop_trust(z, rd32(m + 4));
		drop_trust(z, e->id);
		e->seen = 0;
		return;
	}
	/*
	 * PetNewFlag stays set in later updates: the game shows the
	 * arrival only for an entity new to it
	 */
	fresh = !e->seen || e->id != rd32(m + 4);
	if (fresh)
		e->arriving = !!(m[40] & 0x04);
	/* another entity in the slot */
	if (e->id != rd32(m + 4)) {
		e->kind = XI_NONE;
		e->name[0] = 0;
		e->claim = 0;
	}
	e->id = rd32(m + 4);
	e->is_player = 0;
	e->seen = 1;
	read_head(e, m);
	/* SendFlg's ClaimID, or General, which it comes with too */
	if (flags & 0x06)
		e->claim = rd32(m + 44);
	/*
	 * the name after the model, or after the Look of one dressed; a
	 * trust's first 0x00E (flags 0x57, 1 at +24) has it there unasked
	 */
	sub = rd16(m + 48) & 7;
	if ((flags & 0x08 || (flags == 0x57 && m[24] == 1)) &&
	    (sub == 0 || sub == 1) && n > (sub ? 68u : 52u))
		read_name(e, m, n, sub ? 68 : 52);
	/* a lift (SubKind 3) or a ship (4): its trip */
	if ((sub == 3 || sub == 4) && n >= 0x40) {
		e->trip_from = rd32(m + 0x38);
		e->trip_secs = m[0x3C];
		if (sub == 4 && rd32(m + 0x34) < 0xFFFF)
			e->ship = (uint16_t)(rd32(m + 0x34) + 1);
	}
	if (!(flags & 0x10) && e->kind != XI_NONE &&
	    !(e->kind == XI_MODEL && !e->model))
		return;
	if (sub == 1 && n >= 50 + 18) {
		e->kind = XI_DRESSED;
		for (int k = 0; k < 9; ++k)
			e->look[k] = rd16(m + 50 + 2 * k);
		e->race = (uint8_t)(e->look[0] >> 8);
		e->look[0] &= 0xff;
	} else if (sub == 0) {
		e->kind = XI_MODEL;
		e->model = rd16(m + 50);
	} else {
		e->kind = XI_OTHER;
	}
}

static void read_player(struct xi_zone *z, const uint8_t *m, size_t n)
{
	uint16_t index = rd16(m + 8);
	uint8_t flags = m[10];
	struct xi_entity *e;

	/* an update may stop short of the look or the name */
	if (n < 36 || index >= XI_ENTITIES)
		return;
	e = &z->entity[index];
	if (flags & 0x20) {
		e->seen = 0;
		return;
	}
	e->id = rd32(m + 4);
	e->is_player = 1;
	e->kind = XI_PLAYER;
	e->seen = 1;
	read_head(e, m);
	e->status = player_status(e->status, e->hpp);
	if (e->id == z->login->character && flags & 0x04) {
		z->hpp = e->hpp;
		z->status = e->status;
	}
	/* Flags6's MountIndex */
	if (flags & 0x04 && n >= 72)
		e->mount = (uint8_t)(rd32(m + 68) >> 4);
	if (flags & 0x10 && n >= 72 + 18) {
		for (int k = 0; k < 9; ++k)
			e->look[k] = rd16(m + 72 + 2 * k);
		e->race = (uint8_t)(e->look[0] >> 8);
		e->look[0] &= 0xff;
	}
	if (flags & 0x08 && n > 90)
		read_name(e, m, n, 90);
}

/*
 * A logout or a zone change (0x00B: its kind at +4, 2 for a zone change,
 * then the next zone server's address at +8 and port at +12). Both are
 * taken up by xi_zone_poll, once this packet is acknowledged: a logout
 * ends the zone.
 */
static int read_logout(struct xi_zone *z, const uint8_t *m)
{
	if (m[4] != 2) {
		z->logged_out = 1;
		return 1;
	}
	z->next_ip = (uint32_t)m[8] << 24 | m[9] << 16 | m[10] << 8 | m[11];
	z->next_port = (uint16_t)rd32(m + 12);
	z->changing = 1;
	return 1;
}

/*
 * The next zone: its server, with the key moved on by 2 (its last word, a
 * number), and a login there as at the first. The socket is kept: the
 * server knows our session by our address and port, as the game keeps
 * one socket.
 */
static int change_zone(struct xi_zone *z)
{
	wr32(z->key + 16, rd32(z->key + 16) + 2);
	xi_zone_cipher(&z->cipher, z->key);
	z->ip = z->next_ip ? z->next_ip : z->ip;
	z->port = z->next_port ? z->next_port : z->port;
	z->sent = z->got = 0;
	z->logged_in = z->answered = z->owe_ack = z->changing = 0;
	/* the game dismisses trusts as we change zones */
	drop_trust(z, TRUST_ALL);
	memset(z->entity, 0, sizeof(z->entity));
	g_queued = 0;
	++z->changes;
	if (!xi_udp_retarget(z->sock, z->ip, z->port)) {
		uint16_t local = xi_udp_port(z->sock);

		xi_udp_close(z->sock);
		z->sock = xi_udp_open(z->ip, z->port, local);
	}
	if (z->sock < 0) {
		snprintf(z->err, sizeof(z->err), "no UDP socket to the zone");
		return 0;
	}
	z->last_send_ms = xi_ms();
	if (!send_login(z)) {
		snprintf(z->err, sizeof(z->err), "the login did not go");
		return 0;
	}
	return 1;
}

static struct xi_member *member_of(struct xi_zone *z, uint32_t id)
{
	for (int i = 0; i < z->nmembers; ++i)
		if (z->member[i].id == id)
			return &z->member[i];
	return NULL;
}

/* a member's jobs and levels, four bytes from m; 0 levels say nothing */
static void member_jobs(struct xi_member *p, const uint8_t *m)
{
	if (!m[1])
		return;
	p->job = m[0];
	p->level = m[1];
	p->sub_job = m[2];
	p->sub_level = m[3];
}

/*
 * A party member's HP, MP and TP (0x0DF, the party list's line), and
 * from +0x20 their jobs and levels. The server sends it for each member
 * as it changes; for us, our jobs as 0x061 has them.
 */
static void read_health(struct xi_zone *z, const uint8_t *m, size_t n)
{
	struct xi_member *p;

	if (n < 24)
		return;
	p = member_of(z, rd32(m + 4));
	if (p) {
		p->hp = rd32(m + 8);
		p->mp = rd32(m + 12);
		p->tp = rd32(m + 16);
		p->hpp = m[22];
		p->mpp = m[23];
		if (n >= 0x24)
			member_jobs(p, m + 0x20);
	}
	if (rd32(m + 4) != z->login->character)
		return;
	z->hp = rd32(m + 8);
	z->mp = rd32(m + 12);
	z->tp = rd32(m + 16);
	z->hpp = m[22];
	if (n >= 0x24 && m[0x21]) {
		z->stats.job = m[0x20];
		z->stats.level = m[0x21];
		z->stats.sub_job = m[0x22];
		z->stats.sub_level = m[0x23];
	}
}

/* n bits from bit at of m, the first bit the lowest of its byte */
static uint32_t bits(const uint8_t *m, size_t size, uint32_t at, int n)
{
	uint32_t v = 0;

	for (int i = 0; i < n; ++i, ++at)
		if (at / 8 < size)
			v |= (uint32_t)((m[at / 8] >> (at % 8)) & 1) << i;
	return v;
}

/*
 * An action (0x028, XiPackets world/server/0x0028), in bits from +5:
 * the actor (32), the targets (6), results (4), the category (4), its
 * argument (32: the spell, weapon skill or job ability of categories 4,
 * 3 and 6) and more (32); from bit 150 each target: its id (32) and
 * results (4), each result 85 bits with the animation 5 bits in (12),
 * its info 17 bits in (5: 2 a critical hit), the value 27 bits in (17)
 * and the message 44 bits in (10), then a bit for an added effect (its
 * kind 6, info 4, value 17 and message 10) and one for a reaction
 * (kind 6, info 4, value 14 and message 10). Each result is kept, up to
 * ACTION_RESULTS of them.
 */
#define ACTION_RESULTS (XI_ACTIONS / 2)

/* one result from bit at into a (NULL: skipped); where the next starts */
static uint32_t read_result(const uint8_t *m, size_t n, uint32_t at,
			    struct xi_action *a)
{
	if (a) {
		a->anim = (uint16_t)bits(m, n, at + 5, 12);
		a->crit = !!(bits(m, n, at + 17, 5) & 2);
		a->value = bits(m, n, at + 27, 17);
		a->message = (uint16_t)bits(m, n, at + 44, 10);
	}
	at += 85;
	if (bits(m, n, at++, 1)) {
		if (a) {
			a->added = (uint8_t)bits(m, n, at, 6);
			a->added_value = bits(m, n, at + 10, 17);
			a->added_message = (uint16_t)bits(m, n, at + 27, 10);
		}
		at += 37;
	}
	if (bits(m, n, at++, 1)) {
		if (a) {
			a->react = (uint8_t)bits(m, n, at, 6);
			a->react_value = bits(m, n, at + 10, 14);
			a->react_message = (uint16_t)bits(m, n, at + 24, 10);
		}
		at += 34;
	}
	return at;
}

static void read_action(struct xi_zone *z, const uint8_t *m, size_t n)
{
	uint32_t actor, arg, at = 150;
	uint8_t category;
	int targets, kept = 0;

	if (n < 24)
		return;
	actor = bits(m, n, 40, 32);
	targets = (int)bits(m, n, 72, 6);
	category = (uint8_t)bits(m, n, 82, 4);
	arg = bits(m, n, 86, 32);
	for (int t = 0; t < targets && at / 8 < n; ++t) {
		uint32_t target = bits(m, n, at, 32);
		int results = (int)bits(m, n, at + 32, 4);

		at += 36;
		for (int r = 0; r < results && at / 8 < n; ++r) {
			struct xi_action *a = NULL;

			if (kept < ACTION_RESULTS) {
				a = &z->actions[z->nactions % XI_ACTIONS];
				memset(a, 0, sizeof(*a));
				a->actor = actor;
				a->category = category;
				a->arg = arg;
				a->target = target;
				a->later = kept++ > 0;
			}
			at = read_result(m, n, at, a);
			if (a)
				++z->nactions; /* whole, then seen */
		}
	}
	/* no target: the action alone, as a spell begun with none */
	if (!kept) {
		struct xi_action *a = &z->actions[z->nactions % XI_ACTIONS];

		memset(a, 0, sizeof(*a));
		a->actor = actor;
		a->category = category;
		a->arg = arg;
		++z->nactions;
	}
}

/* an event begun (0x032; 0x034 with eight numbers before the rest) */
/*
 * An event begun: 0x032; 0x034 with eight numbers before the rest; 0x033
 * as 0x032, then four strings of 16 from +0x10 and the numbers from +0x50
 */
static void read_event(struct xi_zone *z, const uint8_t *m, size_t n, int type)
{
	struct xi_event *e = &z->event;
	size_t at = type == 0x034 ? 40 : 8;

	if (n < at + 6 || (type == 0x033 && n < 0x70))
		return;
	memset(e, 0, sizeof(*e));
	e->npc = rd32(m + 4);
	for (int i = 0; type == 0x034 && i < 8; ++i)
		e->num[i] = (int32_t)rd32(m + 8 + 4 * i);
	e->index = rd16(m + at);
	e->zone = rd16(m + at + 2);
	e->id = rd16(m + at + 4);
	if (type == 0x033) {
		memcpy(e->strings, m + 0x10, sizeof(e->strings));
		for (int i = 0; i < 8; ++i)
			e->num[i] = (int32_t)rd32(m + 0x50 + 4 * i);
	}
	++z->events;
}

/*
 * The event's numbers again, after an update of ours: 0x05C eight from
 * +4; 0x05D nine (the first eight kept), then four strings of 16 at +0x28.
 * LandSandBoat answers a battlefield's area with 0x05C, then 0x05D for
 * the record's name with its numbers 0: the 0x05C's numbers stand until
 * the viewer has them (event_nums_held).
 */
static void read_event_numbers(struct xi_zone *z, const uint8_t *m, size_t n,
			       int type)
{
	if (n < 36 || (type == 0x05D && n < 0x68))
		return;
	if (type == 0x05D) {
		memcpy(z->event_strings, m + 0x28, sizeof(z->event_strings));
		++z->event_string_changes;
		if (z->event_nums_held)
			return;
	}
	for (int i = 0; i < 8; ++i)
		z->event_num[i] = (int32_t)rd32(m + 4 + 4 * i);
	z->event_nums_held = type == 0x05C;
	++z->event_nums;
}

/* an NPC's line: 0x036 (id, index, message) or 0x02A (four numbers first) */
static void read_talk(struct xi_zone *z, const uint8_t *m, size_t n,
		      int numbers)
{
	struct xi_talk *t = &z->talk[z->ntalks % XI_TALKS];
	size_t at = numbers ? 24 : 8;
	uint16_t message;

	if (n < at + 4)
		return;
	memset(t, 0, sizeof(*t));
	t->npc = rd32(m + 4);
	for (int i = 0; numbers && i < 4; ++i)
		t->num[i] = (int32_t)rd32(m + 8 + 4 * i);
	t->index = rd16(m + at);
	message = rd16(m + at + 2);
	/* the top bit: without the speaker's name */
	t->message = message & 0x7FFF;
	t->named = !(message & 0x8000);
	++z->ntalks;
}

/*
 * A battlefield's extra (0x075), each one in place of the last. Its
 * flags +0x24 say what it has. 1 a countdown: its start +8 on
 * Vana'diel's clock (the zone-in's, earth seconds), its length +0x0C
 * and the warning +0x10, in seconds. 2 progress bars, when the mode +4
 * is 0xFFFF: from +0x28 six rows of a value and a name of 16. 8 a fence:
 * its middle +0x14 and +0x18, its radius +0x1C and how far it shows
 * +0x20, all in thousandths of a yalm, and blue when +0x25 is set.
 */
static void read_battlefield(struct xi_zone *z, const uint8_t *m, size_t n)
{
	uint64_t now = xi_ms();
	uint32_t clock =
		z->vana_seconds + (uint32_t)((now - z->vana_ms) / 1000);
	int32_t left = (int32_t)(rd32(m + 8) + rd32(m + 0x0C) - clock);

	z->field_end = z->field_warn = 0;
	z->nfield_bars = 0;
	z->fence_r = 0;
	if (m[0x24] & 2 && rd32(m + 4) == 0xFFFF && n >= 0x28 + 6 * 20) {
		for (int k = 0; k < XI_FIELD_BARS; ++k) {
			const uint8_t *r = m + 0x28 + 20 * k;
			struct xi_field_bar *b = &z->field_bar[z->nfield_bars];

			if (!r[4])
				continue;
			b->value = rd32(r);
			memcpy(b->name, r + 4, 16);
			b->name[16] = 0;
			++z->nfield_bars;
		}
	}
	if (m[0x24] & 8) {
		z->fence_x = (int32_t)rd32(m + 0x14) / 1000.0f;
		z->fence_z = (int32_t)rd32(m + 0x18) / 1000.0f;
		z->fence_r = rd32(m + 0x1C) / 1000.0f;
		z->fence_far = rd32(m + 0x20) / 1000.0f;
		z->fence_blue = m[0x25];
	}
	if (!(m[0x24] & 1) || !rd32(m + 0x0C) || left <= 0)
		return;
	z->field_end = now + (uint64_t)left * 1000;
	if (rd32(m + 0x10) && (int32_t)rd32(m + 0x10) < left)
		z->field_warn = z->field_end - (uint64_t)rd32(m + 0x10) * 1000;
}

/*
 * Our pet (0x068, LandSandBoat's CPetSyncPacket): our id +8, then with
 * a pet its index +0x0C, HP and MP percent +0x0E and +0x0F, TP +0x10 and
 * name from +0x18; a short one is the pet gone
 */
static void read_pet(struct xi_zone *z, const uint8_t *m, size_t n)
{
	struct xi_pet *p = &z->pet;

	memset(p, 0, sizeof(*p));
	if (n < 0x19)
		return;
	p->index = rd16(m + 0x0C);
	p->hpp = m[0x0E];
	p->mpp = m[0x0F];
	p->tp = rd16(m + 0x10);
	memcpy(p->name, m + 0x18, n - 0x18 < 16 ? n - 0x18 : 16);
}

/*
 * Merits (0x08C): how many +4, then from +8 each merit's number, the
 * cost of its next upgrade and its count, 4 bytes a merit. A whole list
 * comes in several messages and one merit after a change, so each
 * merit replaces the one of its number.
 */
static void read_merits(struct xi_zone *z, const uint8_t *m, size_t n)
{
	size_t count = rd16(m + 4);

	for (size_t k = 0; k < count && 8 + 4 * k + 4 <= n; ++k) {
		const uint8_t *e = m + 8 + 4 * k;
		uint16_t id = rd16(e);
		int at = 0;

		if (!id)
			continue;
		while (at < z->merit_count && z->merit[at].id != id)
			++at;
		if (at == z->merit_count) {
			if (at == XI_MERITS)
				continue;
			++z->merit_count;
		}
		z->merit[at].id = id;
		z->merit[at].next = e[2];
		z->merit[at].count = e[3];
	}
	++z->status_changes;
}

enum {
	PBX_WORK = 1,
	PBX_SET,
	PBX_SEND,
	PBX_CANCEL,
	PBX_CHECK,
	PBX_RECV,
	PBX_CONFIRM,
	PBX_ACCEPT,
	PBX_REJECT,
	PBX_GET,
	PBX_DELI_OPEN = 0x0D,
	PBX_OPEN,
	PBX_CLOSE,
};

/*
 * A delivery box message (0x04D): what +4, which box +5, a slot +6, an
 * inventory slot +7 (-1 for none, 1 for a Recv), how many +8 (-1 for
 * none) and the player sent to +0x10
 */
static void pbx_to(int command, int box, int slot, int work, int32_t stack,
		   const char *to)
{
	uint8_t m[0x20];

	memset(m, 0, sizeof(m));
	message(m, 0x04D, sizeof(m), 0);
	m[4] = (uint8_t)command;
	m[5] = (uint8_t)box;
	m[6] = (uint8_t)slot;
	m[7] = (uint8_t)work;
	wr32(m + 8, (uint32_t)stack);
	if (to)
		strncpy((char *)m + 0x10, to, 15);
	queue(m, sizeof(m));
}

static void pbx(int command, int box, int slot, int work)
{
	pbx_to(command, box, slot, work, -1, NULL);
}

/* something done in the box, and its answer, for the viewer to say */
static void dbox_did(struct xi_zone *z, int what, uint16_t item, int result)
{
	z->dbox_done = (uint8_t)what;
	z->dbox_item = item;
	z->dbox_result = (uint8_t)result;
	++z->dbox_dones;
}

/* the first empty slot of the box, or -1 */
static int dbox_free(const struct xi_zone *z)
{
	for (int i = 0; i < XI_DBOX; ++i)
		if (!z->dbox[i].item)
			return i;
	return -1;
}

/* a slot as a long answer has it: its item, how many, who, if sent */
static void dbox_slot(struct xi_dbox_slot *d, const uint8_t *m, size_t n)
{
	memset(d, 0, sizeof(*d));
	if (n < 0x3C)
		return;
	d->item = rd16(m + 0x30);
	d->count = rd32(m + 0x38);
	memcpy(d->who, m + 0x14, 16);
	d->sent = m[0x10] == 3;
}

/*
 * The delivery box's answers (0x04B, LandSandBoat's PBX_RESULT): what
 * was asked +4, the box +5, the slot +6, the result +0xC (1 done, 2 a
 * step on the way), a count +0xD to +0xF, then in a long one the slot's
 * state +0x10 (3 sent), who sent it or who it goes to +0x14, the item
 * +0x30 and how many +0x38. Once open we ask for its slots (Work), then
 * what is new (Check): in the box we receive in, its new items, pulled
 * one at a time into empty slots (Recv); in the box we send from, those
 * delivered, cleared out one at a time (Confirm). Taking a received
 * item is an Accept, then a Get; sending is a Set, then a Send.
 */
static void read_dbox(struct xi_zone *z, const uint8_t *m, size_t n)
{
	int command = m[4], slot = (int8_t)m[6], result = m[0x0C];
	int box = z->dbox_open;
	struct xi_dbox_slot *d = slot >= 0 && slot < XI_DBOX ? &z->dbox[slot] :
							       NULL;
	uint16_t item = d ? d->item : 0;

	switch (command) {
	case PBX_OPEN:
	case PBX_DELI_OPEN:
		memset(z->dbox, 0, sizeof(z->dbox));
		z->dbox_open = result != 1	   ? 0 :
			       command == PBX_OPEN ? XI_DBOX_IN :
						     XI_DBOX_OUT;
		if (z->dbox_open)
			pbx(PBX_WORK, z->dbox_open, -1, -1);
		break;
	case PBX_CLOSE:
		z->dbox_open = 0;
		break;
	case PBX_WORK:
	case PBX_RECV:
		if (!d || result != 1)
			break;
		dbox_slot(d, m, n);
		if (command == PBX_WORK && slot == XI_DBOX - 1)
			pbx(PBX_CHECK, box, -1, -1);
		if (command == PBX_RECV && z->dbox_new && --z->dbox_new &&
		    dbox_free(z) >= 0)
			pbx(PBX_RECV, box, dbox_free(z), 1);
		break;
	case PBX_CHECK:
		if (result != 1)
			break;
		z->dbox_new = box == XI_DBOX_IN ? m[0x0E] : m[0x0F];
		if (z->dbox_new && box == XI_DBOX_OUT)
			pbx(PBX_CONFIRM, -1, -1, -1);
		else if (z->dbox_new && dbox_free(z) >= 0)
			pbx(PBX_RECV, box, dbox_free(z), 1);
		break;
	case PBX_CONFIRM:
		if (!d || result != 1)
			break;
		memset(d, 0, sizeof(*d));
		if (z->dbox_new && --z->dbox_new)
			pbx(PBX_CONFIRM, -1, -1, -1);
		break;
	case PBX_ACCEPT:
		if (d && result == 1)
			pbx(PBX_GET, box, slot, -1);
		else
			dbox_did(z, XI_DBOX_TAKEN, item, result);
		break;
	case PBX_SET:
		if (!d || result != 1) {
			dbox_did(z, XI_DBOX_SENT, 0, result);
			break;
		}
		dbox_slot(d, m, n);
		pbx(PBX_SEND, box, slot, -1);
		break;
	case PBX_SEND:
	case PBX_CANCEL:
	case PBX_GET:
	case PBX_REJECT:
		if (result == 2)
			break;
		if (d && result == 1 &&
		    (command == PBX_SEND || command == PBX_CANCEL))
			d->sent = command == PBX_SEND;
		else if (d && result == 1)
			memset(d, 0, sizeof(*d));
		dbox_did(z,
			 command == PBX_SEND   ? XI_DBOX_SENT :
			 command == PBX_CANCEL ? XI_DBOX_CANCELLED :
			 command == PBX_REJECT ? XI_DBOX_RETURNED :
						 XI_DBOX_TAKEN,
			 item, result);
		break;
	}
	++z->dbox_changes;
}

void xi_zone_dbox_open(struct xi_zone *z, int box)
{
	if (!box)
		z->dbox_open = 0;
	pbx(box == XI_DBOX_IN  ? PBX_OPEN :
	    box == XI_DBOX_OUT ? PBX_DELI_OPEN :
				 PBX_CLOSE,
	    -1, -1, -1);
}

void xi_zone_dbox_take(struct xi_zone *z, int slot)
{
	int box = z->dbox_open;

	if (!box || slot < 0 || slot >= XI_DBOX || !z->dbox[slot].item)
		return;
	if (box == XI_DBOX_IN)
		pbx(PBX_ACCEPT, box, slot, -1);
	else
		pbx(z->dbox[slot].sent ? PBX_CANCEL : PBX_GET, box, slot, -1);
}

void xi_zone_dbox_return(struct xi_zone *z, int slot)
{
	if (z->dbox_open == XI_DBOX_IN && slot >= 0 && slot < XI_DBOX &&
	    z->dbox[slot].item)
		pbx(PBX_REJECT, XI_DBOX_IN, slot, -1);
}

void xi_zone_dbox_send(struct xi_zone *z, int slot, int inventory,
		       uint32_t count, const char *to)
{
	if (z->dbox_open == XI_DBOX_OUT && slot >= 0 && slot < XI_DBOX)
		pbx_to(PBX_SET, XI_DBOX_OUT, slot, inventory, (int32_t)count,
		       to);
}

/*
 * The blacklist (0x041): 12 players of 20 bytes from +4, each an id and
 * a name of 16, then flags +0xF4 (1: the first part, the list starts
 * again) and how many +0xF5. One changed (0x042): the player +4 as
 * those, then 0 added, 1 taken off or 2 refused +0x18.
 */
static void read_blacklist(struct xi_zone *z, const uint8_t *m, size_t n,
			   int type)
{
	int count = type == 0x041 ? m[0xF5] : 1;
	int mode = type == 0x042 ? m[0x18] : 0;

	if (type == 0x041 && m[0xF4] & 1)
		z->nblack = 0;
	if (mode == 2) {
		++z->black_failed;
		return;
	}
	for (int k = 0; k < count && k < 12 && 4 + 20 * k + 20 <= (int)n; ++k) {
		const uint8_t *e = m + 4 + 20 * k;
		uint32_t id = rd32(e);
		int at = 0;

		while (at < z->nblack && z->black[at].id != id)
			++at;
		if (mode == 1) {
			if (at < z->nblack)
				z->black[at] = z->black[--z->nblack];
			continue;
		}
		if (at == z->nblack) {
			if (at == XI_BLACKLIST)
				continue;
			++z->nblack;
		}
		z->black[at].id = id;
		memcpy(z->black[at].name, e + 4, 16);
		z->black[at].name[16] = 0;
	}
	++z->black_changes;
}

/*
 * Job points (0x08D): from +4, 64 of 4 bytes, each the job point's
 * number (16 bits: its place in the low 5, its job above), then the
 * next level's cost in the low 10 bits of the next 16 and its level in
 * the top 6. A list comes in several messages and one after a change,
 * so each replaces the one of its number.
 */
static void read_job_points(struct xi_zone *z, const uint8_t *m, size_t n)
{
	for (size_t at = 4; at + 4 <= n && at < 4 + 64 * 4; at += 4) {
		uint16_t id = rd16(m + at), v = rd16(m + at + 2);
		int k = 0;

		if (!id)
			continue;
		while (k < z->njob_points && z->job_point[k].id != id)
			++k;
		if (k == z->njob_points) {
			if (k == XI_JOB_POINTS)
				continue;
			++z->njob_points;
		}
		z->job_point[k].id = id;
		z->job_point[k].next = v & 0x3FF;
		z->job_point[k].level = (uint8_t)(v >> 10);
	}
	++z->status_changes;
}

/*
 * A guild shop's lists (0x083 what it sells, 0x085 what it buys): 30
 * items of 8 bytes from +4 (the item, the count and most, a byte each,
 * the price), then how many +0xF4 and which part +0xF5 (0x40 the first
 * of several, 0x80 and up the last)
 */
static void read_guild_list(struct xi_zone *z, const uint8_t *m, int sell)
{
	struct xi_guild_item *list = sell ? z->guild_sell : z->guild_buy;
	uint8_t *n = sell ? &z->nguild_sell : &z->nguild_buy;
	int part = m[0xF5];

	if (part == 0x40 || part == 0x80)
		*n = 0;
	for (int k = 0; k < m[0xF4] && k < 30 && *n < XI_GUILD_ITEMS; ++k) {
		const uint8_t *e = m + 4 + 8 * k;
		struct xi_guild_item *it = &list[(*n)++];

		it->item = rd16(e);
		it->count = e[2];
		it->most = e[3];
		it->price = (int32_t)rd32(e + 4);
	}
	if (part & 0x80)
		++z->guild_lists;
}

/*
 * A guild purchase's or sale's answer (0x082, 0x084): the item +4, the
 * guild's stock of it after +6, how many we traded +7 (signed: 0 or
 * less, refused)
 */
static void read_guild_trade(struct xi_zone *z, const uint8_t *m, int sell)
{
	struct xi_guild_item *list = sell ? z->guild_sell : z->guild_buy;
	int n = sell ? z->nguild_sell : z->nguild_buy;

	z->guild_item = rd16(m + 4);
	z->guild_traded = (int8_t)m[7];
	z->guild_sold = (uint8_t)sell;
	for (int k = 0; k < n && z->guild_traded > 0; ++k)
		if (list[k].item == z->guild_item)
			list[k].count = m[6];
	++z->guild_trades;
}

/*
 * The linkshell's message (0x0CC): flags +4 (stat 3 in the low 4 bits:
 * we may not set it), the text +8 (128), who set it +0x8C (16) and the
 * kind +0x9C (1 newly set, 2 loaded, 3 an answer with no text)
 */
static void read_ls_message(struct xi_zone *z, const uint8_t *m)
{
	if (rd16(m + 0x9C) == 3) {
		if ((m[4] & 0x0F) == 3)
			++z->ls_denied;
		return;
	}
	memcpy(z->ls_message, m + 8, 128);
	z->ls_message[128] = 0;
	memcpy(z->ls_poster, m + 0x8C, 16);
	z->ls_poster[16] = 0;
	++z->ls_messages;
}

/*
 * Widescan's list (0x0F4): an entity's index (16 bits), level (8) and
 * kind (3) in the word at +4, then its place from us in x and z (16
 * bits each, signed) at +8 and +0xA. 0x0F6 starts (1) and ends (2) a
 * list, or ends tracking (3); 0x0F5 is where the tracked one is: x and
 * z at +4 and +0xC, its index +0x12 and its state +0x14 (2 lost, 3
 * ended).
 */
static void read_scan(struct xi_zone *z, const uint8_t *m, int type)
{
	uint32_t w = rd32(m + 4);
	struct xi_scan *s;

	if (type == 0x0F6) {
		if (m[4] == 1)
			z->nscan = 0;
		else if (m[4] == 2)
			++z->scans;
		else if (m[4] == 3)
			z->track = 0;
		z->scan_none = m[4] == 0x0A;
		if (m[4] == 3 || m[4] == 0x0A) {
			++z->tracks;
			++z->scans;
		}
		return;
	}
	if (type == 0x0F5) {
		if (rd16(m + 0x12) != z->track)
			return;
		if (m[0x14] == 2 || m[0x14] == 3) {
			z->track = 0;
		} else {
			memcpy(&z->track_x, m + 4, 4);
			memcpy(&z->track_z, m + 0x0C, 4);
		}
		++z->tracks;
		return;
	}
	if (z->nscan >= XI_SCANS)
		return;
	s = &z->scan[z->nscan++];
	s->index = (uint16_t)w;
	s->level = (uint8_t)(w >> 16);
	s->kind = (uint8_t)(w >> 24 & 7);
	s->dx = (int16_t)rd16(m + 8);
	s->dz = (int16_t)rd16(m + 0x0A);
}

/*
 * A line of the zone's dialogue with a name (0x027, messageName): the
 * speaker +4 and +8, the line +0x0A (top bit: no speaker), four numbers
 * from +0x10 and the name the line gives at +0x20 (32)
 */
static void read_named_talk(struct xi_zone *z, const uint8_t *m, size_t n)
{
	struct xi_talk *t = &z->talk[z->ntalks % XI_TALKS];

	if (n < 0x40)
		return;
	memset(t, 0, sizeof(*t));
	t->npc = rd32(m + 4);
	t->index = rd16(m + 8);
	t->message = rd16(m + 0x0A) & 0x7FFF;
	t->named = !(rd16(m + 0x0A) & 0x8000);
	for (int i = 0; i < 4; ++i)
		t->num[i] = (int32_t)rd32(m + 0x10 + 4 * i);
	memcpy(t->name, m + 0x20, 32);
	++z->ntalks;
}

/*
 * Our own status (0x037, GP_SERV_SERVERSTATUS): our id after 32 bytes
 * of status icons, our HP percent in the flags after it, then
 * server_status (player_status()): 3 when we are dead, 0 again when we
 * get up
 */
static void read_own_status(struct xi_zone *z, const uint8_t *m, size_t n)
{
	if (n < 49 || rd32(m + 36) != z->login->character)
		return;
	z->hpp = m[42];
	z->status = player_status(m[48], m[42]);
	/*
	 * the effects: a byte each in the 32 before our id, each's top two
	 * bits two bits apiece in the 8 bytes at +0x4C
	 */
	for (int i = 0; n >= 0x54 && i < XI_EFFECTS; ++i)
		z->effects[i] =
			(uint16_t)(m[4 + i] |
				   ((m[0x4C + i / 4] >> (2 * (i % 4)) & 3)
				    << 8));
	/* mount_id: the mount we ride */
	if (n >= 92)
		z->mount = m[91];
	if (z->self_index < XI_ENTITIES) {
		z->entity[z->self_index].status = z->status;
		z->entity[z->self_index].hpp = m[42];
		if (n >= 92)
			z->entity[z->self_index].mount = m[91];
	}
}

/*
 * Who is in the party and the alliance (0x0C8): 20 entries of 12 bytes
 * from +8, each an id first (0 for none) and the party's number in the
 * low bits at +6. Players it leaves out have left. Trusts are kept, as
 * the server lists them only sometimes, unless it lists no one.
 */
static void read_group(struct xi_zone *z, const uint8_t *m, size_t n)
{
	int any = 0, kept = 0;

	for (size_t at = 8; at + 4 <= n && at < 8 + 20 * 12; at += 12)
		any |= rd32(m + at) != 0;
	for (int i = 0; i < z->nmembers; ++i) {
		uint32_t id = z->member[i].id;
		int listed = id >= TRUST_FIRST && any;

		for (size_t at = 8; at + 7 <= n && at < 8 + 20 * 12; at += 12)
			if (rd32(m + at) == id) {
				listed = 1;
				z->member[i].party = m[at + 6] & 3;
			}
		if (listed)
			z->member[kept++] = z->member[i];
	}
	z->nmembers = kept;
}

static size_t min_len(size_t a, size_t b)
{
	return a < b ? a : b;
}

static struct xi_basic *new_basic(struct xi_zone *z)
{
	struct xi_basic *b = &z->basics[z->nbasics++ % XI_BASICS];

	memset(b, 0, sizeof(*b));
	return b;
}

/*
 * The value after key in a standard message's text (0x009): the client
 * looks for each key, then skips spaces. NULL when it isn't there.
 */
static const char *message_key(const char *text, const char *key)
{
	const char *at = strstr(text, key);

	if (!at)
		return NULL;
	at += strlen(key);
	while (*at == ' ' || *at == '\t')
		++at;
	return at;
}

/*
 * A standard message (0x009): its number at +0xA, and from +0xD a text
 * of keys and values ("Para0 5 string2 Name"). Attr 0x10 marks one from
 * another player, which the game drops when they are blacklisted.
 */
static void read_message(struct xi_zone *z, const uint8_t *m, size_t n)
{
	static const char *const para[4] = { "Para0", "Para1", "Para2",
					     "Para3" };
	struct xi_basic *b;
	char text[129];
	const char *v;

	if (n < 0x0D)
		return;
	b = new_basic(z);
	b->standard = 1;
	b->message = rd16(m + 10);
	b->actor = rd32(m + 4);
	memset(text, 0, sizeof(text));
	memcpy(text, m + 0x0D, n - 0x0D < 128 ? n - 0x0D : 128);
	v = message_key(text, "CasUniqueNo");
	if (v)
		b->actor = (uint32_t)strtoul(v, NULL, 10);
	v = message_key(text, "TarUniqueNo");
	if (v)
		b->target = (uint32_t)strtoul(v, NULL, 10);
	for (int k = 0; k < 4; ++k) {
		v = message_key(text, para[k]);
		if (v)
			b->number[k] = (uint32_t)strtoul(v, NULL, 10);
	}
	for (int k = 0; k < 2; ++k) {
		v = message_key(text, k ? "string3" : "string2");
		if (v)
			memcpy(b->string[k], v, min_len(strcspn(v, " \t"), 24));
	}
}

/*
 * a party member (0x0DD): kept by id, a new one at the end. A trust
 * called again comes with a new id, and takes its old place.
 */
/*
 * A member's 0x0DD: its name at +40 is as long as it needs, to 16 bytes,
 * so the packet may end before +56 (LandSandBoat sizes it so).
 */
static void read_member(struct xi_zone *z, const uint8_t *m, size_t n)
{
	struct xi_member *p;
	char name[17] = { 0 };
	uint32_t id;

	if (n < 44)
		return;
	memcpy(name, m + 40, n - 40 < 16 ? n - 40 : 16);
	id = rd32(m + 4);
	p = member_of(z, id);
	for (int i = 0; !p && id >= TRUST_FIRST && i < z->nmembers; ++i)
		if (z->member[i].id >= TRUST_FIRST &&
		    !strncmp(z->member[i].name, name, 16))
			p = &z->member[i];
	if (!p && z->nmembers == XI_MEMBERS)
		return;
	if (!p) {
		p = &z->member[z->nmembers++];
		memset(p, 0, sizeof(*p));
	}
	p->id = id;
	p->hp = rd32(m + 8);
	p->mp = rd32(m + 12);
	p->tp = rd32(m + 16);
	p->index = rd16(m + 24);
	p->mog_open = m[27] & 1;
	p->hpp = m[29];
	p->mpp = m[30];
	p->leader = (rd32(m + 20) >> 2) & 1;
	p->party = rd32(m + 20) & 3;
	p->zone = rd16(m + 32);
	member_jobs(p, m + 34);
	memcpy(p->name, name, sizeof(name));
}

/*
 * an item in a bag (0x01F: count, item, bag, slot, then how it is held,
 * as a linkshell worn; 0x020 has its price before the item, and its
 * extra data after)
 */
static void read_item(struct xi_zone *z, const uint8_t *m, size_t n, int attr)
{
	size_t at = attr ? 12 : 8;

	struct xi_item *it;

	if (n < at + 5 || m[at + 2] >= XI_BAGS || m[at + 3] >= XI_BAG_SLOTS)
		return;
	it = &z->bag[m[at + 2]][m[at + 3]];
	if (it->id != rd16(m + at)) {
		it->price = 0;
		memset(it->ext, 0, XI_ITEM_EXT);
	}
	it->id = rd16(m + at);
	it->count = rd32(m + 4);
	it->lock = m[at + 4];
	if (attr)
		it->price = rd32(m + 8);
	if (attr && n >= at + 5 + XI_ITEM_EXT)
		memcpy(it->ext, m + at + 5, XI_ITEM_EXT);
	++z->bag_changes;
}

/*
 * An item's count changed (0x01E: the count, the bag, its slot): 0 is
 * the slot emptied
 */
static void read_count(struct xi_zone *z, const uint8_t *m, size_t n)
{
	struct xi_item *it;

	if (n < 12 || m[8] >= XI_BAGS || m[9] >= XI_BAG_SLOTS)
		return;
	it = &z->bag[m[8]][m[9]];
	it->count = rd32(m + 4);
	if (!it->count) {
		it->id = 0;
		it->lock = 0;
		it->price = 0;
		memset(it->ext, 0, XI_ITEM_EXT);
	}
	++z->bag_changes;
}

/*
 * Our Mog House's flags (0x067, our own): whose we visit (+0x20), ours
 * open to visitors (+0x24), and its 2F open to us (+0x27)
 */
static void read_mog_flags(struct xi_zone *z, const uint8_t *m)
{
	z->mog_host = rd32(m + 0x20);
	z->mog_open = m[0x24] & 1;
	z->mog_2f = m[0x27] & 1;
}

/* each bag's size (0x01C: a byte each, from +4), the inventory's first */
static void read_bag_sizes(struct xi_zone *z, const uint8_t *m, size_t n)
{
	for (int b = 0; b < XI_BAGS && 4u + b < n; ++b)
		z->bag_size[b] = m[4 + b];
}

/*
 * What we look like (0x051, GrapIDTbl: the race and face, then the
 * eight pieces as 0x00D has them), after we change what we wear
 */
static void read_our_look(struct xi_zone *z, const uint8_t *m, size_t n)
{
	struct xi_entity *e;

	if (n < 4 + 18 || z->self_index >= XI_ENTITIES)
		return;
	e = &z->entity[z->self_index];
	for (int k = 0; k < 9; ++k)
		e->look[k] = rd16(m + 4 + 2 * k);
	e->race = (uint8_t)(e->look[0] >> 8);
	e->look[0] &= 0xff;
}

/* what an equipment slot wears (0x050: the item's slot, ours, its bag) */
static void read_worn(struct xi_zone *z, const uint8_t *m, size_t n)
{
	if (n < 8 || m[5] >= 16)
		return;
	z->worn[m[5]].slot = m[4];
	z->worn[m[5]].bag = m[6];
	++z->bag_changes;
}

/* Records of Eminence (0x110, 0x111, 0x112): offsets from the header */
static void read_roe(struct xi_zone *z, const uint8_t *m, size_t n, int type)
{
	if (type == 0x110 && n >= 0x14) {
		z->roe_sparks = rd32(m + 4) & 0xFFFFFF;
		z->roe_deeds = rd16(m + 8);
		memcpy(z->roe_gate, m + 0x0C, 8);
	} else if (type == 0x111 && n >= 4 + 4 * 64) {
		for (int i = 0; i < 64; ++i)
			z->roe_slot[i] = rd32(m + 4 + 4 * i);
	} else if (type == 0x112 && n >= 0x86 && rd16(m + 0x84) < 4) {
		memcpy(z->roe_done + 128 * rd16(m + 0x84), m + 4, 128);
		z->roe_quarters |= (uint8_t)(1u << rd16(m + 0x84));
	} else {
		return;
	}
	++z->roe_changes;
}

/*
 * A block of the Unities' rankings (0x063 kind 7), as the client keeps
 * them (FFXiMain 0x10099151): the members and the points
 */
static void read_unity(struct xi_zone *z, const uint8_t *m)
{
	int week = m[8] ? 1 : 0;
	uint32_t *to = m[9] == 1 ? z->unity_members[week] :
		       m[9] == 2 ? z->unity_points[week] :
				   NULL;

	for (int k = 0; to && k < XI_UNITIES; ++k)
		to[k] = rd32(m + 0xC + 4 * k);
	if (m[9] == 31)
		z->unity_ready[week] = 1;
	++z->unity_changes;
}

static void read_stats(struct xi_zone *z, const uint8_t *m, size_t n)
{
	struct xi_stats *s = &z->stats;

	if (n >= 0x5C) {
		uint32_t u = rd32(m + 0x58);

		z->unity = u & 31;
		z->unity_rank = (u >> 5) & 31;
		z->unity_accolades = (u >> 10) & 0x1FFFF;
		++z->roe_changes;
		++z->unity_changes;
	}
	if (n >= 0x64) {
		z->unity_personal[1] = rd16(m + 0x5C);
		z->unity_personal[0] = rd16(m + 0x5E);
		z->unity_chat = m[0x60] & 1;
	}
	if (n < 52)
		return;
	s->hp_max = (int32_t)rd32(m + 4);
	s->mp_max = (int32_t)rd32(m + 8);
	s->job = m[12];
	s->level = m[13];
	s->sub_job = m[14];
	s->sub_level = m[15];
	for (int i = 0; i < 7; ++i) {
		s->base[i] = rd16(m + 20 + 2 * i);
		s->bonus[i] = (int16_t)rd16(m + 34 + 2 * i);
	}
	s->attack = (int16_t)rd16(m + 48);
	s->defence = (int16_t)rd16(m + 50);
	s->exp = rd16(m + 0x10);
	s->exp_next = rd16(m + 0x12);
	if (n < 0x51)
		return;
	for (int i = 0; i < 8; ++i)
		s->resist[i] = (int16_t)rd16(m + 0x34 + 2 * i);
	s->title = rd16(m + 0x44);
	s->rank = rd16(m + 0x46);
	s->rank_points = rd16(m + 0x48) & 0xFFF;
	s->home = rd16(m + 0x4A);
	s->nation = m[0x50];
}

/* a line of chat (0x017): its kind at +4, who at +8, the text at +23 */
static void read_chat(struct xi_zone *z, const uint8_t *m, size_t n)
{
	struct xi_chat *c = &z->chat[z->nchats % XI_CHATS];
	size_t len = n > 23 ? n - 23 : 0;

	if (n < 24)
		return;
	c->kind = m[4];
	memcpy(c->name, m + 8, 15);
	c->name[15] = 0;
	if (len >= sizeof(c->text))
		len = sizeof(c->text) - 1;
	memcpy(c->text, m + 23, len);
	c->text[len] = 0;
	++z->nchats;
}

/*
 * A custom menu (0x017 kind 12 from "_CUSTOM_MENU"): "title""one""two"
 * from +23, each string in quotes with nothing between them. The title
 * comes first, then the options.
 */
static int read_menu(struct xi_zone *z, const uint8_t *m, size_t n)
{
	const char *p = (const char *)m + 23, *end = (const char *)m + n;
	int k = -1;

	if (n < 24 || m[4] != 12 ||
	    strncmp((const char *)m + 8, "_CUSTOM_MENU", 15))
		return 0;
	z->nmenu_options = 0;
	z->menu_title[0] = 0;
	while (p < end && *p && k < XI_MENU_OPTIONS) {
		const char *q;
		char *to;
		size_t len, most;

		if (*p++ != '"')
			continue;
		for (q = p; q < end && *q && *q != '"'; ++q)
			;
		to = k < 0 ? z->menu_title : z->menu_option[k];
		most = k < 0 ? sizeof(z->menu_title) :
			       sizeof(z->menu_option[0]);
		len = (size_t)(q - p) < most ? (size_t)(q - p) : most - 1;
		memcpy(to, p, len);
		to[len] = 0;
		if (k >= 0)
			z->nmenu_options = k + 1;
		++k;
		p = q < end && *q ? q + 1 : q;
	}
	++z->menus;
	return 1;
}

/*
 * The auction house (0x04C, XiPackets world/server/0x004C): the command
 * at +4, our sale's slot at +5, the result at +6 and its status at +7;
 * the command's numbers from +8 (a price, an item and a stack flag, or
 * the fee, the inventory slot and the item); then a sale from +0x14: its
 * state, the item at +0x28, how many at +0x2A, the price at +0x2C
 */
static void read_auction(struct xi_zone *z, const uint8_t *m, size_t n)
{
	int8_t slot;

	if (n < 0x3C)
		return;
	slot = (int8_t)m[5];
	if (m[4] == 0x02 && m[6] == 1) {
		++z->auc.opens;
		return;
	}
	/* a sale's slot named, on opening or after a change */
	if ((m[4] == 0x0C || m[4] == XI_AUC_CHECK) && slot >= 0 &&
	    slot < XI_SALE_SLOTS) {
		struct xi_sale *s = &z->auc.sale[slot];

		s->stat = m[0x14];
		s->item = rd16(m + 0x28);
		s->count = m[0x2A];
		s->price = rd32(m + 0x2C);
		if (!s->item)
			s->stat = 0;
		++z->auc.sales;
		/* a cancel's answer (0 done, else refused) is a result too */
		if (m[4] == XI_AUC_CHECK || m[6] == 1)
			return;
	}
	z->auc.command = m[4];
	z->auc.slot = slot;
	z->auc.result = m[6];
	z->auc.status = m[7];
	if (m[4] == XI_AUC_ASK_FEE) {
		z->auc.fee = rd32(m + 8);
		z->auc.item = rd16(m + 0x0E);
		z->auc.stacks = rd32(m + 0x10);
	} else {
		z->auc.price = rd32(m + 8);
		z->auc.item = rd16(m + 0x0C);
		z->auc.stacks = rd32(m + 0x10);
	}
	++z->auc.results;
}

/*
 * What we know, a bit a number: the spells (0x0AA, from +4), the weapon
 * skills and the job abilities (0x0AC, 64 bytes each from +4)
 */
/*
 * A shop's list (0x03C), up to 19 items a part: the first's place in the
 * list at +4, then from +8, 12 bytes each, a price (32 bits), an item
 * (16 bits) and its place in the list (8 bits)
 */
static void read_shop_list(struct xi_zone *z, const uint8_t *m, size_t n)
{
	uint16_t first;

	if (n < 8)
		return;
	first = rd16(m + 4);
	if (!first)
		z->nshop = 0;
	for (size_t at = 8; at + 12 <= n; at += 12) {
		struct xi_shop_item *it;

		if (z->nshop >= XI_SHOP_ITEMS)
			break;
		it = &z->shop[z->nshop++];
		it->price = rd32(m + at);
		it->item = rd16(m + at + 4);
		it->index = m[at + 6];
	}
}

/* the price for what we would sell (0x03D, its type 0) and its slot */
static void read_appraisal(struct xi_zone *z, const uint8_t *m, size_t n)
{
	if (n < 10 || m[9])
		return;
	z->appraise_price = rd32(m + 4);
	z->appraise_slot = m[8];
	++z->appraisals;
}

/* what we bought (0x03F): its place in the shop's list and how many */
static void read_bought(struct xi_zone *z, const uint8_t *m, size_t n)
{
	if (n < 12)
		return;
	z->bought_index = rd16(m + 4);
	z->bought_count = rd32(m + 8);
	++z->bought;
}

/* a message the Status pages show, kept whole (struct xi_zone) */
/*
 * Our effects' ends (0x063 kind 9): 32 icons from +8, then from +0x48
 * when each ends, in Vana'diel's timestamp (the zone-in's clock, earth
 * seconds) times 60, kept only to 32 bits; 0x7FFFFFFF for no end
 */
static void read_effect_times(struct xi_zone *z, const uint8_t *m)
{
	uint64_t now = xi_ms();
	uint32_t clock =
		z->vana_seconds + (uint32_t)((now - z->vana_ms) / 1000);

	for (int i = 0; i < XI_EFFECTS; ++i) {
		uint32_t end = rd32(m + 0x48 + 4 * i);
		uint32_t left = (end - clock * 60u) / 60u;

		z->effect_icon[i] = rd16(m + 8 + 2 * i);
		/* an end a day or more away is no end the game counts down */
		z->effect_end[i] = end == 0x7FFFFFFF || left > 86400 ?
					   0 :
					   now + (uint64_t)left * 1000;
	}
}

/*
 * The party's effects (0x076): five members of 48 bytes from +4, each
 * its id, index, two high bits an effect (64 bits at +8) and the effects'
 * low bytes (32 from +0x10)
 */
static void read_party_effects(struct xi_zone *z, const uint8_t *m, size_t n)
{
	for (size_t at = 4; at + 48 <= n && at < 4 + 5 * 48; at += 48) {
		struct xi_member *p = member_of(z, rd32(m + at));
		uint64_t high = (uint64_t)rd32(m + at + 8) |
				(uint64_t)rd32(m + at + 12) << 32;

		if (!p)
			continue;
		for (int i = 0; i < XI_MEMBER_EFFECTS; ++i)
			p->effects[i] =
				(uint16_t)(m[at + 16 + i] |
					   ((high >> (2 * i)) & 3) << 8);
	}
}

static void read_status(struct xi_zone *z, const uint8_t *m, size_t n, int type)
{
	uint8_t *to = type == 0x01B		? z->job_info :
		      type == 0x062		? z->skills :
		      type == 0x113		? z->currency :
		      type == 0x118		? z->currency2 :
		      n > 5 && rd16(m + 4) == 2 ? z->merits :
		      n > 5 && rd16(m + 4) == 5 ? z->job_points :
						  NULL;
	size_t most = type == 0x01B   ? sizeof(z->job_info) :
		      type == 0x062   ? sizeof(z->skills) :
		      type == 0x113   ? sizeof(z->currency) :
		      type == 0x118   ? sizeof(z->currency2) :
		      to == z->merits ? sizeof(z->merits) :
					sizeof(z->job_points);

	if (type == 0x063 && n >= 0xC8 && rd16(m + 4) == 9) {
		read_effect_times(z, m);
		return;
	}
	if (type == 0x063 && n >= 0xC + 4 * XI_UNITIES && rd16(m + 4) == 7) {
		read_unity(z, m);
		return;
	}
	if (type == 0x063 && n >= 8 + sizeof(z->teleports) &&
	    rd16(m + 4) == 6) {
		memcpy(z->teleports, m + 8, sizeof(z->teleports));
		z->teleports_ready = 1;
		return;
	}
	if (!to)
		return;
	memset(to, 0, most);
	memcpy(to, m, n < most ? n : most);
	++z->status_changes;
}

/*
 * A log (0x056): its 32 bytes of bits from +4, its type at +0x24. A key
 * item table (0x055): its 64 bytes of bits from +4, which table at +0x84.
 */
static void read_log(struct xi_zone *z, const uint8_t *m, size_t n, int type)
{
	unsigned int t;

	if (type == 0x055 && n >= 0x88) {
		t = m[0x84];
		if (t < XI_KEY_TABLES) {
			memcpy(z->key_items[t], m + 4, 64);
			z->key_seen |= (uint8_t)(1u << t);
		}
		return;
	}
	if (n < 0x26)
		return;
	t = rd16(m + 0x24);
	if (t == 0xFFFF)
		memcpy(z->missions, m + 4, 32);
	else if (t == 0xFFFE)
		memcpy(z->voracious, m + 4, 32);
	else if (t / 8 < XI_LOGS)
		memcpy(z->log[t / 8], m + 4, 32);
	else
		return;
	++z->logs;
}

static void read_known(struct xi_zone *z, const uint8_t *m, size_t n, int type)
{
	if (type == 0x0AA && n >= 4 + sizeof(z->spells)) {
		memcpy(z->spells, m + 4, sizeof(z->spells));
	} else if (type == 0x0AC && n >= 4 + 128) {
		memcpy(z->weapon_skills, m + 4, 64);
		memcpy(z->job_abilities, m + 68, 64);
		if (n >= 0xE4) {
			memcpy(z->pet_abilities, m + 0x84, 64);
			memcpy(z->traits, m + 0xC4, 32);
		}
	}
}

/*
 * A trade (XiPackets world/server/0x0021 to 0x0025): asked of us (0x021:
 * who, their index), a step of it (0x022: who, the step, their index),
 * what they put in (0x023: count, the counter, item, a byte, the slot)
 * and what we did (0x025: count, item, the slot)
 */
static void read_trade(struct xi_zone *z, const uint8_t *m, size_t n, int type)
{
	int slot;

	if (type == 0x021 && n >= 0x0C) {
		z->trade_from = rd32(m + 4);
		z->trade_from_index = rd16(m + 8);
		++z->trade_asks;
	} else if (type == 0x022 && n >= 0x0E) {
		z->trade_by = rd32(m + 4);
		z->trade_kind = rd32(m + 8);
		if (z->trade_kind == XI_TRADE_OPEN) {
			memset(z->trade_item, 0, sizeof(z->trade_item));
			memset(z->trade_count, 0, sizeof(z->trade_count));
			z->trade_counter = 0;
		}
		++z->trade_steps;
	} else if (type == 0x023 && n >= 0x0E) {
		slot = m[0x0D];
		z->trade_counter = rd16(m + 8);
		if (slot < XI_TRADE_WINDOW) {
			z->trade_count[1][slot] = rd32(m + 4);
			z->trade_item[1][slot] = rd16(m + 0x0A);
		}
		++z->trade_changes;
	} else if (type == 0x025 && n >= 0x0C) {
		slot = m[0x0A];
		if (slot < XI_TRADE_WINDOW) {
			z->trade_count[0][slot] = rd32(m + 4);
			z->trade_item[0][slot] = rd16(m + 8);
		}
		++z->trade_changes;
	}
}

/*
 * An item of the bazaar we look at (0x105): its price +4, how many +8,
 * the item +0x0E and its slot +0x10. A slot seen again is updated.
 */
static void read_bazaar_item(struct xi_zone *z, const uint8_t *m)
{
	struct xi_bazaar_item *b = NULL;

	for (int i = 0; i < z->nbazaar && !b; ++i)
		if (z->bazaar[i].slot == m[0x10])
			b = &z->bazaar[i];
	if (!b && z->nbazaar == XI_BAZAAR)
		return;
	if (!b)
		b = &z->bazaar[z->nbazaar++];
	b->slot = m[0x10];
	b->item = rd16(m + 0x0E);
	b->count = rd32(m + 8);
	b->price = rd32(m + 4);
	++z->bazaar_changes;
}

/* a linkshell's name, 6 bits a letter, high bit first: 1-26 a-z, 27-52 A-Z */
static void read_ls_name(char out[17], const uint8_t p[16])
{
	int k;

	for (k = 0; k < 16; ++k) {
		int code = 0;

		for (int b = k * 6; b < k * 6 + 6; ++b)
			code = code << 1 | (p[b >> 3] >> (7 - (b & 7)) & 1);
		if (code < 1 || code > 52)
			break;
		out[k] = (char)(code <= 26 ? 'a' + code - 1 : 'A' + code - 27);
	}
	out[k] = 0;
}

/*
 * A player checked (0x0C9): their id +4 and the mode +0x0A. Mode 1: the
 * linkshell's name +0x10, jobs +0x22 and +0x23, levels +0x24 and +0x25.
 * Mode 3: how many items +0x0B, then each of 28 bytes from +0x0C, the
 * item first and its slot at +2. A new player starts afresh.
 */
static void read_inspect(struct xi_zone *z, const uint8_t *m, size_t n)
{
	struct xi_inspect *t = &z->inspect;

	if (t->id != rd32(m + 4)) {
		memset(t, 0, sizeof(*t));
		t->id = rd32(m + 4);
	}
	if (m[0x0A] == 1 && n >= 0x26) {
		read_ls_name(t->linkshell, m + 0x10);
		t->job = m[0x22];
		t->sub_job = m[0x23];
		t->level = m[0x24];
		t->sub_level = m[0x25];
	} else if (m[0x0A] == 3) {
		for (int i = 0;
		     i < m[0x0B] && i < 8 && 0x0C + 28 * (size_t)(i + 1) <= n;
		     ++i) {
			const uint8_t *e = m + 0x0C + 28 * i;

			if (e[2] < 16)
				t->gear[e[2]] = rd16(e);
		}
	}
	++z->inspects;
}

/*
 * An item into the treasure pool (0x0D2, XiPackets world/server/0x00D2):
 * how many at +4, the item +0x10, its slot +0x14, our lot +0x1E, the
 * best lot +0x26 and whose name +0x28. The notice's 0x16 bytes are
 * all a short one has.
 */
static void read_trophy(struct xi_zone *z, const uint8_t *m)
{
	struct xi_trophy *t;

	if (m[0x14] >= XI_POOL)
		return;
	t = &z->pool[m[0x14]];
	memset(t, 0, sizeof(*t));
	t->item = rd16(m + 0x10);
	t->count = rd32(m + 4);
	if (((rd16(m) >> 9) & 0x7F) * 4 >= 0x38) {
		t->my_lot = rd16(m + 0x1E);
		t->best_lot = rd16(m + 0x26);
		memcpy(t->best_name, m + 0x28, 16);
	}
	++z->pool_changes;
}

/* the game's standard messages the pool's news is worded in (file 7031) */
enum { STD_LOT = 17, STD_OBTAINS = 18, STD_LOST = 164, STD_NO_ROOM = 208 };

/*
 * The pool's news (0x0D3): the best lot's id +4 and its name +0x16, the
 * lot +0x0E; who lotted +8, their lot +0x12 (0xFFFF a pass) and name
 * +0x26; the slot +0x14, and how it stands +0x15: 0 lotted, 1 won, 2 not
 * taken (the winner's bags full, or no winner), 3 lost. Said as the
 * game says it, in standard messages.
 */
static void read_trophy_end(struct xi_zone *z, const uint8_t *m)
{
	uint8_t slot = m[0x14], judge = m[0x15];
	struct xi_trophy *t = slot < XI_POOL ? &z->pool[slot] : NULL;
	struct xi_basic *b;
	uint16_t lot = rd16(m + 0x12);

	if (!t)
		return;
	if (judge == 0) {
		t->best_lot = rd16(m + 0x0E);
		memcpy(t->best_name, m + 0x16, 16);
		if (rd32(m + 8) == z->login->character)
			t->my_lot = lot;
		b = new_basic(z);
		b->standard = 1;
		b->number[0] = t->item;
		if (lot == XI_PASSED) {
			b->message = XI_STD_PASS;
		} else {
			b->message = STD_LOT;
			snprintf(b->string[0], sizeof(b->string[0]), "%u", lot);
		}
		memcpy(b->string[1], m + 0x26, 16);
		++z->pool_changes;
		return;
	}
	b = new_basic(z);
	b->standard = 1;
	b->number[0] = t->item;
	if (judge == 1) {
		b->message = STD_OBTAINS;
		memcpy(b->string[0], m + 0x16, 16);
	} else if (judge == 2 && rd32(m + 4) == z->login->character) {
		b->message = STD_NO_ROOM;
	} else {
		b->message = STD_LOST;
	}
	memset(t, 0, sizeof(*t));
	++z->pool_changes;
}

/*
 * A notice (LandSandBoat's s2c layouts): 0x070 another's synthesis, its
 * result at +4, count +6, item +8 and name +0x1E; 0x0D2 an item found,
 * on whom at +8, the item +0x10 and its pool slot +0x14; 0x0CA a check's
 * bazaar message at +4, its flags +0x7F and the name +0x80. 0x0CA's
 * bazaar flag (bit 0) is always set; bit 1 is ours, which comes at
 * every zone-in, and is kept as no notice.
 */
static void read_notice(struct xi_zone *z, const uint8_t *m, int type)
{
	struct xi_notice *t = &z->notices[z->nnotices++ % XI_NOTICES];

	memset(t, 0, sizeof(*t));
	t->type = (uint16_t)type;
	if (type == 0x070) {
		t->result = m[4];
		t->count = m[6];
		t->item = rd16(m + 8);
		memcpy(t->name, m + 0x1E, sizeof(t->name) - 1);
	} else if (type == 0x0D2) {
		t->who = rd32(m + 8);
		t->item = rd16(m + 0x10);
		t->result = m[0x14];
		read_trophy(z, m);
	} else if (m[0x7F] & 2) {
		--z->nnotices;
	} else {
		memcpy(t->text, m + 4, sizeof(t->text) - 1);
		memcpy(t->name, m + 0x80, sizeof(t->name) - 1);
	}
}

/*
 * A party invite (0x0DC, XiPackets world/server/0x00DC): who, their
 * index, two bytes, then their name (16)
 */
static void read_invite(struct xi_zone *z, const uint8_t *m, size_t n)
{
	if (n < 28)
		return;
	z->invite_from = rd32(m + 4);
	memcpy(z->invite_name, m + 12, 16);
	z->invite_name[16] = 0;
	++z->invites;
}

/*
 * The abilities' recasts (0x119, XiPackets world/server/0x0119): 31
 * timers from +4, each 8 bytes: seconds left (16 bits), a byte, the
 * timer's id, then more the server adds to the seconds (16 bits)
 */
static void read_recasts(struct xi_zone *z, const uint8_t *m, size_t n)
{
	if (n < 4 + 31 * 8)
		return;
	for (int i = 0; i < 31; ++i) {
		const uint8_t *t = m + 4 + 8 * i;

		z->recast_left[i] = (uint16_t)(rd16(t) + rd16(t + 4));
		z->recast_id[i] = t[3];
	}
	++z->recasts;
}

/*
 * An entity put somewhere in the zone (0x05B, and 0x065 for us): x, y,
 * z, its id and index, a mode and a heading. Modes 2, 8 and 9 only lock,
 * unlock or fade, and 10 only turns. A script's setPos and a monster's
 * draw-in move us this way.
 */
static void read_place(struct xi_zone *z, const uint8_t *m, size_t n)
{
	uint32_t id;
	uint16_t index;
	float yaw;
	struct xi_entity *e;

	if (n < 24 || m[22] == 2 || m[22] == 8 || m[22] == 9)
		return;
	id = rd32(m + 16);
	index = rd16(m + 20);
	yaw = (float)(int8_t)m[23] * 6.2831853f / 256.0f;
	if (id == z->login->character) {
		if (m[22] != 10)
			for (int i = 0; i < 3; ++i)
				z->pos[i] = rdf(m + 4 + 4 * i);
		z->yaw = yaw;
		++z->moved;
		return;
	}
	if (index >= XI_ENTITIES || z->entity[index].id != id)
		return;
	e = &z->entity[index];
	if (m[22] != 10)
		for (int i = 0; i < 3; ++i)
			e->pos[i] = rdf(m + 4 + 4 * i);
	e->yaw = (float)m[23] * 6.2831853f / 256.0f;
}

static int take(struct xi_zone *z, uint8_t *p, size_t n)
{
	uint8_t body[8192];
	uint16_t id = rd16(p);
	uint32_t nbits;
	long len;
	uint8_t sum[16];

	if (n <= HDR + 20)
		return 1;
	xi_blowfish_run(&z->cipher, p + HDR, ((n - HDR) / 4) & ~(size_t)1, 0);
	xi_md5(p + HDR, n - HDR - 16, sum);
	++z->received;
	if (memcmp(sum, p + n - 16, 16)) {
		++z->unreadable; /* another key, or damaged */
		z->unreadable_size = (uint32_t)n;
		return 1;
	}
	if (n > z->largest_read)
		z->largest_read = (uint32_t)n;
	taken(rd16(p + 2));
	if (z->got && (int16_t)(id - z->got) <= 0)
		return 1; /* one we have, sent again */
	z->got = id;
	z->answered = 1;
	z->owe_ack = 1;
	nbits = rd32(p + n - 20);
	len = xi_huffman_decode(z->huffman, p + HDR, n - HDR - 20, nbits, body,
				sizeof(body));
	if (getenv("XI_DEBUG")) {
		fprintf(stderr, "packet %u: %ld bytes:", id, len);
		for (long o = 0; o + 4 <= len && (body[o + 1] & 0xFE);
		     o += (body[o + 1] & 0xFE) * 2)
			fprintf(stderr, " %03X", rd16(body + o) & 0x1FF);
		fprintf(stderr, "\n");
	}
	if (len < 0)
		return 1;
	for (long o = 0; o + 4 <= len;) {
		size_t size = (body[o + 1] & 0xFE) * 2;
		uint16_t type = rd16(body + o) & 0x1FF;

		if (!size || o + (long)size > len)
			break;
		++z->counts[type];
		if (type == 0x00A)
			read_login(z, body + o, size);
		else if (type == 0x00D || type == 0x00E) {
			if (type == 0x00D)
				read_player(z, body + o, size);
			else
				read_npc(z, body + o, size);
			if (size >= 10)
				ask_entity(z, rd16(body + o + 8));
		} else if (type == 0x0DF)
			read_health(z, body + o, size);
		else if (type == 0x028)
			read_action(z, body + o, size);
		else if (type == 0x038)
			read_scheduler(z, body + o, size);
		else if (type == 0x032 || type == 0x034 || type == 0x033)
			read_event(z, body + o, size, type);
		else if (type == 0x05C || type == 0x05D)
			read_event_numbers(z, body + o, size, type);
		else if (type == 0x01D)
			z->bags_ready = 1;
		else if (type >= 0x110 && type <= 0x112)
			read_roe(z, body + o, size, type);
		else if (type == 0x052)
			++z->event_answers;
		else if (type == 0x037)
			read_own_status(z, body + o, size);
		else if (type == 0x0DD)
			read_member(z, body + o, size);
		else if (type == 0x0C8)
			read_group(z, body + o, size);
		else if (type == 0x076)
			read_party_effects(z, body + o, size);
		else if (type == 0x036 || type == 0x02A)
			read_talk(z, body + o, size, type == 0x02A);
		else if ((type == 0x083 || type == 0x085) && size >= 0xF6)
			read_guild_list(z, body + o, type == 0x085);
		else if ((type == 0x082 || type == 0x084) && size >= 8)
			read_guild_trade(z, body + o, type == 0x084);
		else if (type == 0x10A && size >= 0x1A) {
			/* a sale: how many +4, the item +8, who bought +0xA */
			z->sold_count = rd32(body + o + 4);
			z->sold_item = rd16(body + o + 8);
			memcpy(z->sold_to, body + o + 0x0A, 16);
			z->sold_to[16] = 0;
			++z->bazaar_sales;
		} else if (type == 0x086 && size >= 5) {
			z->guild_state = body[o + 4];
			++z->guild_opens;
		} else if ((type == 0x041 && size >= 0xF6) ||
			   (type == 0x042 && size >= 0x19)) {
			read_blacklist(z, body + o, size, type);
		} else if (type == 0x08D && size >= 8) {
			read_job_points(z, body + o, size);
		} else if (type == 0x057 && size >= 0x0A) {
			/* its start +4, the weather +8 */
			z->weather = rd16(body + o + 8);
		} else if (type == 0x0AE && size >= 12) {
			memcpy(z->mounts, body + o + 4, 8);
		} else if (type == 0x0CC && size >= 0xA0) {
			read_ls_message(z, body + o);
		} else if (type == 0x0E0 && size >= 8) {
			/* which linkshell +4 (1 or 2), its slot +5 */
			uint8_t which = body[o + 4];

			if (which == 1 || which == 2)
				z->ls_slot[which - 1] = body[o + 5];
		} else if ((type == 0x0F4 && size >= 0x0C) ||
			   (type == 0x0F5 && size >= 0x15) ||
			   (type == 0x0F6 && size >= 5))
			read_scan(z, body + o, type);
		else if (type == 0x04B && size >= 0x14)
			read_dbox(z, body + o, size);
		else if (type == 0x08C && size >= 8)
			read_merits(z, body + o, size);
		else if (type == 0x027)
			read_named_talk(z, body + o, size);
		else if (type == 0x075 && size >= 0x28)
			read_battlefield(z, body + o, size);
		else if (type == 0x068 && size >= 0x0C &&
			 rd32(body + o + 8) == z->login->character)
			read_pet(z, body + o, size);
		else if (type == 0x067 && size >= 0x28 && body[o + 4] == 2 &&
			 rd32(body + o + 8) == z->login->character)
			read_mog_flags(z, body + o);
		else if (type == 0x065 || type == 0x05B)
			read_place(z, body + o, size);
		else if (type == 0x01F || type == 0x020)
			read_item(z, body + o, size, type == 0x020);
		else if (type == 0x01E)
			read_count(z, body + o, size);
		else if (type == 0x01C)
			read_bag_sizes(z, body + o, size);
		else if (type == 0x051)
			read_our_look(z, body + o, size);
		else if (type == 0x050)
			read_worn(z, body + o, size);
		else if (type == 0x061)
			read_stats(z, body + o, size);
		else if (type == 0x017) {
			if (!read_menu(z, body + o, size))
				read_chat(z, body + o, size);
		} else if (type == 0x04C)
			read_auction(z, body + o, size);
		else if (type == 0x05F && size >= 8 && body[o + 4] < 8)
			z->music[body[o + 4]] = rd16(body + o + 6);
		else if (type == 0x03C)
			read_shop_list(z, body + o, size);
		else if (type == 0x03E)
			++z->shop_opens;
		else if (type == 0x02E)
			++z->mog_menus;
		else if (type == 0x03D)
			read_appraisal(z, body + o, size);
		else if (type == 0x03F)
			read_bought(z, body + o, size);
		else if (type == 0x0AA || type == 0x0AC)
			read_known(z, body + o, size, type);
		else if (type == 0x119)
			read_recasts(z, body + o, size);
		else if (type == 0x0F9 && size >= 12) {
			z->res_type = rd16(body + o + 10);
			++z->res_offers;
		} else if (type == 0x0DC)
			read_invite(z, body + o, size);
		else if (type == 0x1A2 && size >= 8) {
			uint8_t *p = z->pf[z->npf++ % XI_PF_RING];

			memset(p, 0, XI_PF_SIZE);
			memcpy(p, body + o,
			       size < XI_PF_SIZE ? size : XI_PF_SIZE);
		} else if (type >= 0x021 && type <= 0x025 && type != 0x024)
			read_trade(z, body + o, size, type);
		else if (type == 0x055 || type == 0x056)
			read_log(z, body + o, size, type);
		else if (type == 0x029 && size >= 0x1A) {
			struct xi_basic *b = new_basic(z);

			b->actor = rd32(body + o + 4);
			b->target = rd32(body + o + 8);
			b->number[0] = rd32(body + o + 0x0C);
			b->number[1] = rd32(body + o + 0x10);
			b->message = rd16(body + o + 0x18) & 0x7FFF;
		} else if (type == 0x02D && size >= 0x1A) {
			/* 0x029's, its numbers after the indexes */
			struct xi_basic *b = new_basic(z);

			b->actor = rd32(body + o + 4);
			b->target = rd32(body + o + 8);
			b->number[0] = rd32(body + o + 0x10);
			b->number[1] = rd32(body + o + 0x14);
			b->message = rd16(body + o + 0x18) & 0x7FFF;
		} else if (type == 0x009) {
			read_message(z, body + o, size);
		} else if (type == 0x053 && size >= 0x0E) {
			/* a standard message by number, and two numbers */
			struct xi_basic *b = new_basic(z);

			b->standard = 1;
			b->number[0] = rd32(body + o + 4);
			b->number[1] = rd32(body + o + 8);
			b->message = rd16(body + o + 12);
		} else if (type == 0x04F) {
			/* all taken off; what is worn comes again (0x050) */
			memset(z->worn, 0, sizeof(z->worn));
		} else if (type == 0x115 && size >= 0x18) {
			/* a fish hooked: seven words from +4, then two more */
			for (int i = 0; i < 7; ++i)
				z->fish[i] = rd16(body + o + 4 + 2 * i);
			z->fish_sense = body[o + 0x12];
			z->fish_intuition = rd32(body + o + 0x14);
			++z->bites;
		} else if (type == 0x105 && size >= 0x14) {
			read_bazaar_item(z, body + o);
		} else if (type == 0x106 && size >= 0x08) {
			z->bazaar_result = rd32(body + o + 4);
			++z->bazaar_buys;
		} else if (type == 0x0C9 && size >= 0x0C) {
			read_inspect(z, body + o, size);
		} else if (type == 0x0D3 && size >= 0x36) {
			read_trophy_end(z, body + o);
		} else if ((type == 0x070 && size >= 0x2E) ||
			   (type == 0x0D2 && size >= 0x16) ||
			   (type == 0x0CA && size >= 0x90)) {
			read_notice(z, body + o, type);
		} else if (type == 0x030 && size >= 0x0E) {
			z->synth_actor = rd32(body + o + 4);
			z->synth_effect = rd16(body + o + 0x0A);
			z->synth_param = body[o + 0x0C];
			++z->synth_starts;
		} else if (type == 0x02F && size >= 0x0C) {
			z->dig_actor = rd32(body + o + 4);
			++z->digs;
		} else if (type == 0x05A && size >= 0x18) {
			struct xi_emote *m =
				&z->emotes[z->nemotes++ % XI_EMOTES];

			m->actor = rd32(body + o + 4);
			m->target = rd32(body + o + 8);
			m->emote = rd16(body + o + 0x10);
			m->param = rd16(body + o + 0x12);
			m->mode = body[o + 0x16];
		} else if (type == 0x06F && size >= 0x1A) {
			z->synth_result = body[o + 4];
			z->synth_count = body[o + 6];
			z->synth_item = rd16(body + o + 8);
			for (int i = 0; i < 8; ++i)
				z->synth_lost[i] =
					rd16(body + o + 0x0A + 2 * i);
			++z->synths;
		} else if (type == 0x01B || type == 0x062 || type == 0x063 ||
			   type == 0x113 || type == 0x118)
			read_status(z, body + o, size, type);
		else if (type == 0x05E && size > 4) {
			memcpy(z->conquest, body + o + 4,
			       size - 4 < sizeof(z->conquest) ?
				       size - 4 :
				       sizeof(z->conquest));
			++z->conquests;
		} else if (type == 0x00B) {
			if (!read_logout(z, body + o))
				return 0;
		} else {
			int at = z->nunhandled++ % XI_UNHANDLED;

			z->unhandled[at].type = type;
			z->unhandled[at].size = (uint16_t)size;
			z->unread[type >> 3] |= (uint8_t)(1 << (type & 7));
		}
		o += size;
	}
	return 1;
}

/* when the zone server last sent anything, for SILENCE_MS */
static uint64_t g_heard;

int xi_zone_start(struct xi_zone *z, const struct xi_login *l,
		  const struct xi_huffman *h)
{
	memset(z, 0, sizeof(*z));
	z->login = l;
	z->huffman = h;
	z->ip = l->zone_ip;
	z->port = l->zone_port;
	memcpy(z->key, l->zone_key, 20);
	xi_zone_cipher(&z->cipher, z->key);
	g_queued = 0;
	g_heard = xi_ms();
	z->sock = xi_udp_open(z->ip, z->port, 0);
	if (z->sock < 0) {
		snprintf(z->err, sizeof(z->err), "no UDP socket to the zone");
		return 0;
	}
	z->last_send_ms = xi_ms();
	if (!send_login(z)) {
		snprintf(z->err, sizeof(z->err), "the login did not go");
		return 0;
	}
	return 1;
}

int xi_zone_poll(struct xi_zone *z, int wait_ms)
{
	uint8_t p[RECV_MOST];
	uint64_t until = xi_ms() + wait_ms;
	long n;

	/* with no wait, what has come is taken and nothing more waited for */
	do {
		n = xi_udp_recv(z->sock, p, sizeof(p), wait_ms ? 10 : 0);
		/* a socket that fails is as one that is quiet: see the sends */
		if (n < 0) {
			++z->recv_failed;
			z->recv_error = xi_sock_error();
		}
		if (n > 0) {
			if ((uint32_t)n > z->largest)
				z->largest = (uint32_t)n;
			g_heard = xi_ms();
			if (!take(z, p, (size_t)n))
				return 0;
		}
	} while (wait_ms ? xi_ms() < until : n > 0);
	/* a logout acknowledged, which ends the zone */
	if (z->logged_out) {
		send_packet(z);
		snprintf(z->err, sizeof(z->err), "logged out");
		return 0;
	}
	/* the zone change acknowledged with the old key, then the next zone */
	if (z->changing) {
		send_packet(z);
		g_heard = xi_ms();
		return change_zone(z);
	}
	if (xi_ms() - g_heard >
	    (z->login->server.plain ?
		     (z->answered ? LOCAL_SILENCE_MS : LOCAL_FIRST_MS) :
		     SILENCE_MS)) {
		if (z->not_sent_in_a_row)
			snprintf(z->err, sizeof(z->err),
				 "packets do not go (error %d)", z->send_error);
		else
			snprintf(
				z->err, sizeof(z->err),
				"the zone server went quiet (%lu in, ours #%u, theirs #%u, %d waiting)",
				(unsigned long)z->received, z->sent, z->got,
				g_queued);
		return 0;
	}
	if (z->owe_ack || xi_ms() - z->last_send_ms >= SEND_EVERY_MS) {
		z->owe_ack = 0;
		/* until the server answers, the login goes again */
		if (!z->answered)
			send_login(z), z->last_send_ms = xi_ms();
		else if (!send_packet(z)) {
			/*
			 * UDP loses packets anyway, and the next one carries
			 * what this one did. Wi-Fi that drops for a moment
			 * (ENETDOWN) leaves the socket refusing: it is opened
			 * again each second the sends fail, until the server
			 * has gone quiet (SILENCE_MS).
			 */
			++z->not_sent;
			++z->not_sent_in_a_row;
			z->send_error = xi_sock_error();
			if (xi_ms() - z->reopened_ms >= 1000) {
				uint16_t local = xi_udp_port(z->sock);

				z->reopened_ms = xi_ms();
				xi_udp_close(z->sock);
				z->sock = xi_udp_open(z->ip, z->port, local);
			}
		} else {
			z->not_sent_in_a_row = 0;
		}
	}
	return 1;
}

void xi_zone_tell(struct xi_zone *z, const char *to, const char *text)
{
	uint8_t m[136];
	size_t n = strlen(text), size;

	(void)z;
	if (n > sizeof(m) - 24)
		n = sizeof(m) - 24;
	/*
	 * 3 at +4 (the server refuses others), the name (15 bytes) at +6,
	 * the text and its zero at +21
	 */
	size = (21 + n + 1 + 3) & ~(size_t)3;
	memset(m, 0, sizeof(m));
	message(m, 0x0B6, size, 0);
	m[4] = 3;
	memcpy(m + 6, to, strnlen(to, 15));
	memcpy(m + 21, text, n);
	queue(m, size);
}

/*
 * The server looks for ": Result (" and takes what follows, less the
 * last character, as the option's name. "Canceled." there cancels.
 */
void xi_zone_menu_answer(struct xi_zone *z, const char *option)
{
	char line[112];

	snprintf(line, sizeof(line), "GMTELL(%.15s): Result (%.64s)",
		 z->menu_title, option ? option : "Canceled.");
	xi_zone_tell(z, "_CUSTOM_MENU", line);
}

/* XiPackets world/client/0x004E: laid out as the server's 0x04C */
void xi_zone_auction(struct xi_zone *z, int command, int slot, uint32_t price,
		     uint16_t item, uint8_t inventory, int stack)
{
	uint8_t m[0x3C];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x04E, sizeof(m), 0);
	m[4] = (uint8_t)command;
	m[5] = (uint8_t)(int8_t)slot;
	wr32(m + 8, price);
	/* the server counts a stack as 0 and one item as 1 */
	if (command == XI_AUC_ASK_FEE) {
		wr16(m + 0x0C, inventory);
		wr16(m + 0x0E, item);
	} else if (command == XI_AUC_SELL) {
		wr16(m + 0x0C, inventory);
	} else {
		wr16(m + 0x0C, item);
	}
	wr32(m + 0x10, !stack);
	queue(m, sizeof(m));
}

/*
 * The party's commands (XiPackets world/client/0x006E, 0x006F, 0x0071,
 * 0x0074, 0x0077, 0x00DC): kind 0 is the party, 5 the alliance
 */
#define ALLIANCE_KIND 5

void xi_zone_invite(struct xi_zone *z, uint32_t id, uint16_t index,
		    int alliance)
{
	uint8_t m[12];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x06E, sizeof(m), 0);
	wr32(m + 4, id);
	wr16(m + 8, index);
	m[0x0A] = alliance ? ALLIANCE_KIND : 0;
	queue(m, sizeof(m));
}

void xi_zone_invite_answer(struct xi_zone *z, int join)
{
	uint8_t m[8];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x074, sizeof(m), 0);
	m[4] = join ? 1 : 0;
	queue(m, sizeof(m));
}

void xi_zone_pf(struct xi_zone *z, const uint8_t m[XI_PF_ASK])
{
	uint8_t p[XI_PF_ASK];

	(void)z;
	memcpy(p, m, sizeof(p));
	message(p, 0x1A2, sizeof(p), 0);
	queue(p, sizeof(p));
}

void xi_zone_leave_party(struct xi_zone *z, int alliance)
{
	uint8_t m[8];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x06F, sizeof(m), 0);
	m[4] = alliance ? ALLIANCE_KIND : 0;
	queue(m, sizeof(m));
}

void xi_zone_kick(struct xi_zone *z, const char *name)
{
	uint8_t m[28];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x071, sizeof(m), 0);
	strncpy((char *)m + 12, name, 15);
	queue(m, sizeof(m));
}

void xi_zone_make_leader(struct xi_zone *z, const char *name)
{
	uint8_t m[24];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x077, sizeof(m), 0);
	strncpy((char *)m + 4, name, 16);
	queue(m, sizeof(m));
}

/* the party flag (bit 0 of the settings), SetFlg 1 turning it on, 2 off */
void xi_zone_seek_party(struct xi_zone *z, int on)
{
	uint8_t m[20];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x0DC, sizeof(m), 0);
	wr32(m + 4, 1);
	m[16] = on ? 1 : 2;
	queue(m, sizeof(m));
}

void xi_zone_trade_answer(struct xi_zone *z, int step)
{
	uint8_t m[12];

	memset(m, 0, sizeof(m));
	message(m, 0x033, sizeof(m), 0);
	wr32(m + 4, (uint32_t)step);
	wr16(m + 8, z->trade_counter);
	queue(m, sizeof(m));
}

void xi_zone_trade_put(struct xi_zone *z, int slot, uint16_t item,
		       uint8_t inventory, uint32_t count)
{
	uint8_t m[12];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x034, sizeof(m), 0);
	wr32(m + 4, count);
	wr16(m + 8, item);
	m[10] = inventory;
	m[11] = (uint8_t)slot;
	queue(m, sizeof(m));
}

void xi_zone_trade_ask(struct xi_zone *z, uint32_t id, uint16_t index)
{
	uint8_t m[12];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x032, sizeof(m), 0);
	wr32(m + 4, id);
	wr16(m + 8, index);
	queue(m, sizeof(m));
}

void xi_zone_say(struct xi_zone *z, int kind, const char *text)
{
	uint8_t m[128];
	size_t n = strlen(text), size;

	(void)z;
	if (n > sizeof(m) - 8)
		n = sizeof(m) - 8;
	/* the kind at +4, then the text and its zero */
	size = (6 + n + 1 + 3) & ~(size_t)3;
	memset(m, 0, sizeof(m));
	message(m, 0x0B5, size, 0);
	m[4] = (uint8_t)kind;
	memcpy(m + 6, text, n);
	queue(m, size);
}

void xi_zone_use(struct xi_zone *z, uint32_t id, uint16_t index, int action,
		 uint32_t what)
{
	uint8_t m[28];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x01A, sizeof(m), 0);
	wr32(m + 4, id);
	wr16(m + 8, index);
	wr16(m + 10, (uint16_t)action);
	wr32(m + 12, what);
	queue(m, sizeof(m));
}

void xi_zone_act(struct xi_zone *z, uint32_t id, uint16_t index, int action)
{
	xi_zone_use(z, id, index, action, 0);
}

/*
 * 0x029: how many at +4, the bags from and to at +8 and +9, the slots
 * from and to at +0x0A and +0x0B
 */
void xi_zone_move(struct xi_zone *z, uint32_t count, uint8_t from_bag,
		  uint8_t from_slot, uint8_t to_bag, uint8_t to_slot)
{
	uint8_t m[12];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x029, sizeof(m), 0);
	wr32(m + 4, count);
	m[8] = from_bag;
	m[9] = to_bag;
	m[0x0A] = from_slot;
	m[0x0B] = to_slot;
	queue(m, sizeof(m));
}

void xi_zone_stand(struct xi_zone *z)
{
	uint8_t m[8];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x0E8, sizeof(m), 0);
	m[4] = 2;
	queue(m, sizeof(m));
}

void xi_zone_emote(struct xi_zone *z, uint32_t id, uint16_t index,
		   uint8_t emote, uint16_t param)
{
	uint8_t m[16];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x05D, sizeof(m), 0);
	wr32(m + 4, id);
	wr16(m + 8, index);
	m[10] = emote;
	/* mode 0: the text and the motion */
	m[11] = 0;
	wr16(m + 12, param);
	queue(m, sizeof(m));
}

void xi_zone_rest(struct xi_zone *z)
{
	uint8_t m[8];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x0E8, sizeof(m), 0);
	m[4] = 1;
	queue(m, sizeof(m));
}

void xi_zone_sitchair(struct xi_zone *z, uint8_t mode, uint8_t chair)
{
	uint8_t m[12];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x113, sizeof(m), 0);
	wr32(m + 4, mode);
	wr32(m + 8, chair);
	queue(m, sizeof(m));
}

/* 0x083: how many at +4, the place in the shop's list at +0x0A */
void xi_zone_shop_buy(struct xi_zone *z, uint16_t index, uint32_t count)
{
	uint8_t m[16];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x083, sizeof(m), 0);
	wr32(m + 4, count);
	wr16(m + 0x0A, index);
	queue(m, sizeof(m));
}

/* the last 0x084 asked, which the sale sends again */
static uint8_t g_appraise[12];

/* 0x084: how many at +4, the item at +8, its inventory slot at +0x0A */
void xi_zone_shop_appraise(struct xi_zone *z, uint8_t slot, uint16_t item,
			   uint32_t count)
{
	(void)z;
	memset(g_appraise, 0, sizeof(g_appraise));
	message(g_appraise, 0x084, sizeof(g_appraise), 0);
	wr32(g_appraise + 4, count);
	wr16(g_appraise + 8, item);
	g_appraise[0x0A] = slot;
	queue(g_appraise, sizeof(g_appraise));
}

/*
 * 0x085: the item the shop last priced, sold; its flag at +4 must be 1.
 * The server takes it only right after a 0x084, and our position goes
 * between them, so the 0x084 goes again just before it.
 */
void xi_zone_shop_sell(struct xi_zone *z)
{
	uint8_t m[8];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x085, sizeof(m), 0);
	wr16(m + 4, 1);
	queue(g_appraise, sizeof(g_appraise));
	queue(m, sizeof(m));
}

/*
 * 0x036, GP_CLI_COMMAND_ITEM_TRANSFER: the NPC, ten counts from +8 and
 * ten inventory slots from +0x30, the NPC's index at +0x3A and how many
 * of the ten are filled at +0x3C
 */
void xi_zone_trade(struct xi_zone *z, uint32_t id, uint16_t index,
		   const uint8_t *slot, const uint32_t *count, int n)
{
	uint8_t m[64];

	(void)z;
	if (n < 1 || n > XI_TRADE_SLOTS)
		return;
	memset(m, 0, sizeof(m));
	message(m, 0x036, sizeof(m), 0);
	wr32(m + 4, id);
	for (int k = 0; k < n; ++k) {
		wr32(m + 8 + 4 * k, count[k]);
		m[0x30 + k] = slot[k];
	}
	wr16(m + 0x3A, index);
	m[0x3C] = (uint8_t)n;
	queue(m, sizeof(m));
}

void xi_zone_item(struct xi_zone *z, uint32_t id, uint16_t index, int bag,
		  int slot)
{
	uint8_t m[20];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x037, sizeof(m), 0);
	wr32(m + 4, id);
	wr16(m + 12, index);
	m[14] = (uint8_t)slot;
	wr32(m + 16, (uint32_t)bag);
	queue(m, sizeof(m));
}

void xi_zone_synth(struct xi_zone *z, uint16_t crystal, int crystal_slot, int n,
		   const uint16_t *items, const uint8_t *slots)
{
	uint8_t m[0x24];

	(void)z;
	if (n > 8)
		n = 8;
	memset(m, 0, sizeof(m));
	message(m, 0x096, sizeof(m), 0);
	wr16(m + 6, crystal);
	m[8] = (uint8_t)crystal_slot;
	m[9] = (uint8_t)n;
	for (int i = 0; i < n; ++i) {
		wr16(m + 0x0A + 2 * i, items[i]);
		m[0x1A + i] = slots[i];
	}
	queue(m, sizeof(m));
}

void xi_zone_ask(struct xi_zone *z, uint16_t type)
{
	/*
	 * the header alone, as LandSandBoat checks; 0x059 (a synthesis's
	 * end) has 12 bytes of nothing after it
	 */
	uint8_t m[16];
	size_t n = type == 0x059 ? sizeof(m) : 4;

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, type, n, 0);
	queue(m, n);
}

void xi_zone_roe(struct xi_zone *z, uint16_t id, int set)
{
	uint8_t m[8];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, set ? 0x10C : 0x10D, sizeof(m), 0);
	wr16(m + 4, id);
	queue(m, sizeof(m));
}

void xi_zone_roe_claim(struct xi_zone *z, uint16_t id)
{
	uint8_t m[8];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x10E, sizeof(m), 0);
	wr16(m + 4, id);
	queue(m, sizeof(m));
}

/*
 * 0x051: how many +4, then from +8 each piece's inventory slot, its
 * equipment slot and its bag, 4 bytes a piece
 */
void xi_zone_equip_set(struct xi_zone *z, const struct xi_set_piece *p, int n)
{
	uint8_t m[8 + 4 * 16];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x051, sizeof(m), 0);
	m[4] = (uint8_t)n;
	for (int k = 0; k < n && k < 16; ++k) {
		m[8 + 4 * k] = p[k].slot;
		m[9 + 4 * k] = p[k].kind;
		m[10 + 4 * k] = p[k].bag;
	}
	queue(m, sizeof(m));
}

/*
 * 0x053: how many +4, the mode +5 (0 off, 3 set), then from +8 each
 * piece as 0x051's and its item, 8 bytes a piece
 */
void xi_zone_lockstyle(struct xi_zone *z, const struct xi_set_piece *p, int n)
{
	uint8_t m[8 + 8 * 16];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x053, sizeof(m), 0);
	m[4] = (uint8_t)n;
	m[5] = n ? 3 : 0;
	for (int k = 0; k < n && k < 16; ++k) {
		m[8 + 8 * k] = p[k].slot;
		m[9 + 8 * k] = p[k].kind;
		m[10 + 8 * k] = p[k].bag;
		wr16(m + 12 + 8 * k, p[k].item);
	}
	queue(m, sizeof(m));
}

void xi_zone_bazaar_setting(struct xi_zone *z, int setting)
{
	uint8_t m[8];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, setting ? 0x10B : 0x109, setting ? 8 : 4, 0);
	queue(m, setting ? 8 : 4);
}

/* 0x10A: the inventory slot +4, the price +8 */
void xi_zone_bazaar_price(struct xi_zone *z, int slot, uint32_t price)
{
	uint8_t m[12];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x10A, sizeof(m), 0);
	m[4] = (uint8_t)slot;
	wr32(m + 8, price);
	queue(m, sizeof(m));
}

void xi_zone_guild_list(struct xi_zone *z, int selling)
{
	uint8_t m[4];

	(void)z;
	message(m, selling ? 0x0AD : 0x0AB, sizeof(m), 0);
	queue(m, sizeof(m));
}

/* 0x0AA and 0x0AC: the item +4, the inventory slot +6, how many +7 */
void xi_zone_guild_trade(struct xi_zone *z, uint16_t item, int slot, int count,
			 int sell)
{
	uint8_t m[8];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, sell ? 0x0AC : 0x0AA, sizeof(m), 0);
	wr16(m + 4, item);
	m[6] = (uint8_t)slot;
	m[7] = (uint8_t)count;
	queue(m, sizeof(m));
}

/*
 * 0x0E1 and 0x0E2: flags +4 (0x40 a new message), the linkshell +5 (its
 * top 2 bits: 0 the first, 1 the second, unlike 0x0C4's), then the text
 * +0x10 (128)
 */
static void lsmes(int type, const char *text)
{
	uint8_t m[0x90];

	memset(m, 0, sizeof(m));
	message(m, type, sizeof(m), 0);
	m[4] = text ? 0x40 : 0;
	m[5] = 0; /* the first linkshell */
	if (text)
		strncpy((char *)m + 0x10, text, 127);
	queue(m, sizeof(m));
}

void xi_zone_lsmes_get(struct xi_zone *z)
{
	(void)z;
	lsmes(0x0E1, NULL);
}

void xi_zone_lsmes_set(struct xi_zone *z, const char *text)
{
	(void)z;
	lsmes(0x0E2, text);
}

/*
 * 0x0C4: the colour +4 (its alpha 15 in the top 4 bits; only a new
 * linkshell's is used), the item's slot +6 and bag +7, 1 to wear or 0
 * to take off +8, a new linkshell's name +0xC, which linkshell +0x1B
 */
void xi_zone_linkshell(struct xi_zone *z, int slot, int wear, int which)
{
	uint8_t m[0x1C];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x0C4, sizeof(m), 0);
	wr16(m + 4, 0xF000);
	m[6] = (uint8_t)slot;
	m[8] = !!wear;
	m[0x1B] = (uint8_t)which;
	queue(m, sizeof(m));
}

/* 0x0F2: the state +4 (1 as we walk, 2 in an event), the sub-map +6 */
void xi_zone_submap(struct xi_zone *z, uint16_t number)
{
	uint8_t m[8];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x0F2, sizeof(m), 0);
	wr16(m + 4, 1);
	wr16(m + 6, number);
	queue(m, sizeof(m));
}

void xi_zone_widescan(struct xi_zone *z)
{
	uint8_t m[8];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x0F4, sizeof(m), 0);
	wr32(m + 4, 1);
	queue(m, sizeof(m));
}

void xi_zone_track(struct xi_zone *z, uint16_t index)
{
	uint8_t m[8];

	memset(m, 0, sizeof(m));
	message(m, index ? 0x0F5 : 0x0F6, sizeof(m), 0);
	wr32(m + 4, index);
	z->track = index;
	queue(m, sizeof(m));
}

static void merit_message(int kind, int param, uint16_t id)
{
	uint8_t m[12];

	memset(m, 0, sizeof(m));
	message(m, 0x0BE, sizeof(m), 0);
	m[4] = (uint8_t)kind;
	m[5] = (uint8_t)param;
	wr16(m + 6, id);
	queue(m, sizeof(m));
}

/* 0x03D: the player's id +4 and name +8, then 0 to add, 1 to remove */
void xi_zone_blacklist(struct xi_zone *z, uint32_t id, const char *name,
		       int add)
{
	uint8_t m[0x1C];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x03D, sizeof(m), 0);
	wr32(m + 4, id);
	strncpy((char *)m + 8, name, 15);
	m[0x18] = add ? 0 : 1;
	queue(m, sizeof(m));
}

void xi_zone_job_point(struct xi_zone *z, uint16_t id)
{
	uint8_t m[8];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x0BF, sizeof(m), 0);
	wr16(m + 4, id);
	queue(m, sizeof(m));
}

void xi_zone_merit(struct xi_zone *z, uint16_t id, int raise)
{
	(void)z;
	/* the server takes the merit's number halved */
	merit_message(3, !!raise, id >> 1);
}

void xi_zone_merit_mode(struct xi_zone *z, int limit)
{
	(void)z;
	merit_message(2, !!limit, 0);
}

void xi_zone_sort(struct xi_zone *z, int bag)
{
	uint8_t m[8];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x03A, sizeof(m), 0);
	m[4] = (uint8_t)bag;
	queue(m, sizeof(m));
}

void xi_zone_check(struct xi_zone *z, uint32_t id, uint16_t index)
{
	uint8_t m[16];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x0DD, sizeof(m), 0);
	wr32(m + 4, id);
	wr16(m + 8, index);
	queue(m, sizeof(m));
}

void xi_zone_equip(struct xi_zone *z, int bag, int slot, int equip_slot)
{
	uint8_t m[8];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x050, sizeof(m), 0);
	m[4] = (uint8_t)slot;
	m[5] = (uint8_t)equip_slot;
	m[6] = (uint8_t)bag;
	queue(m, sizeof(m));
}

static void zone_line(struct xi_zone *z, const char name[4], uint8_t exit,
		      uint8_t mode)
{
	uint8_t m[24];

	memset(m, 0, sizeof(m));
	message(m, 0x05E, sizeof(m), 0);
	memcpy(m + 4, name, 4);
	for (int i = 0; i < 3; ++i)
		memcpy(m + 8 + 4 * i, &z->pos[i], 4);
	wr16(m + 20, z->self_index);
	m[22] = exit;
	m[23] = mode;
	queue(m, sizeof(m));
}

void xi_zone_line(struct xi_zone *z, const char name[4])
{
	zone_line(z, name, 0, 0);
}

void xi_zone_mog_exit(struct xi_zone *z, uint8_t mode)
{
	zone_line(z, "zmrq", z->mog_exit, mode);
}

void xi_zone_bazaar_view(struct xi_zone *z, uint32_t id, uint16_t index)
{
	uint8_t m[12];

	z->nbazaar = 0;
	++z->bazaar_changes;
	memset(m, 0, sizeof(m));
	message(m, 0x105, sizeof(m), 0);
	wr32(m + 4, id);
	wr16(m + 8, index);
	queue(m, sizeof(m));
}

void xi_zone_bazaar_buy(struct xi_zone *z, uint8_t slot, uint32_t count)
{
	uint8_t m[12];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x106, sizeof(m), 0);
	m[4] = slot;
	wr32(m + 8, count);
	queue(m, sizeof(m));
}

void xi_zone_fishing(struct xi_zone *z, int mode, int32_t para, int32_t para2)
{
	uint8_t m[20];

	memset(m, 0, sizeof(m));
	message(m, 0x110, sizeof(m), 0);
	wr32(m + 4, z->login->character);
	wr32(m + 8, (uint32_t)para);
	wr16(m + 12, z->self_index);
	m[14] = (uint8_t)mode;
	wr32(m + 16, (uint32_t)para2);
	queue(m, sizeof(m));
}

void xi_zone_lot(struct xi_zone *z, uint8_t slot)
{
	uint8_t m[8];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x041, sizeof(m), 0);
	m[4] = slot;
	queue(m, sizeof(m));
}

void xi_zone_pass(struct xi_zone *z, uint8_t slot)
{
	uint8_t m[8];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x042, sizeof(m), 0);
	m[4] = slot;
	queue(m, sizeof(m));
}

void xi_zone_job(struct xi_zone *z, uint8_t main, uint8_t sub)
{
	uint8_t m[8];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x100, sizeof(m), 0);
	m[4] = main;
	m[5] = sub;
	queue(m, sizeof(m));
}

void xi_zone_unity_ask(struct xi_zone *z, int week)
{
	uint8_t m[8];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x116, sizeof(m), 0);
	m[4] = week ? 1 : 0;
	queue(m, sizeof(m));
}

void xi_zone_unity_chat(struct xi_zone *z, int on)
{
	uint8_t m[8];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x118, sizeof(m), 0);
	m[4] = on ? 1 : 0;
	queue(m, sizeof(m));
}

/* cancels a status effect of ours by its icon (0x0F1: the buff at +4) */
void xi_zone_cancel_buff(struct xi_zone *z, uint16_t buff)
{
	uint8_t m[8];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x0F1, sizeof(m), 0);
	wr16(m + 4, buff);
	queue(m, sizeof(m));
}

/*
 * throws away how many of an item (0x028: how many, 32 bits at +4, then
 * its bag and slot)
 */
void xi_zone_drop(struct xi_zone *z, uint8_t bag, uint8_t slot, uint32_t count)
{
	uint8_t m[12];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x028, sizeof(m), 0);
	wr32(m + 4, count);
	m[8] = bag;
	m[9] = slot;
	queue(m, sizeof(m));
}

/* a Mog Safe item's request: item, slot, bag, from +4 */
static void myroom(uint16_t type, size_t size, uint16_t item, uint8_t bag,
		   uint8_t slot, uint8_t *m)
{
	memset(m, 0, size);
	message(m, type, size, 0);
	wr16(m + 4, item);
	m[6] = slot;
	m[7] = bag;
}

void xi_zone_furn_place(struct xi_zone *z, uint16_t item, uint8_t bag,
			uint8_t slot, uint8_t floor, const uint8_t at[4])
{
	uint8_t m[16];

	(void)z;
	myroom(0x0FA, sizeof(m), item, bag, slot, m);
	m[8] = floor;
	memcpy(m + 9, at, 4);
	queue(m, sizeof(m));
}

void xi_zone_furn_remove(struct xi_zone *z, uint16_t item, uint8_t bag,
			 uint8_t slot)
{
	uint8_t m[8];

	(void)z;
	myroom(0x0FB, sizeof(m), item, bag, slot, m);
	queue(m, sizeof(m));
}

void xi_zone_pot_add(struct xi_zone *z, uint16_t pot, uint8_t bag, uint8_t slot,
		     uint16_t item, uint8_t item_bag, uint8_t item_slot)
{
	uint8_t m[12];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x0FC, sizeof(m), 0);
	wr16(m + 4, pot);
	wr16(m + 6, item);
	m[8] = slot;
	m[9] = item_slot;
	m[10] = bag;
	m[11] = item_bag;
	queue(m, sizeof(m));
}

void xi_zone_pot_examine(struct xi_zone *z, uint16_t pot, uint8_t bag,
			 uint8_t slot)
{
	uint8_t m[8];

	(void)z;
	myroom(0x0FD, sizeof(m), pot, bag, slot, m);
	queue(m, sizeof(m));
}

void xi_zone_pot_crop(struct xi_zone *z, uint16_t pot, uint8_t bag,
		      uint8_t slot, int uproot)
{
	uint8_t m[12];

	(void)z;
	myroom(0x0FE, sizeof(m), pot, bag, slot, m);
	m[8] = uproot ? 1 : 0;
	queue(m, sizeof(m));
}

void xi_zone_pot_dry(struct xi_zone *z, uint16_t pot, uint8_t bag, uint8_t slot)
{
	uint8_t m[8];

	(void)z;
	myroom(0x0FF, sizeof(m), pot, bag, slot, m);
	queue(m, sizeof(m));
}

void xi_zone_mog_open(struct xi_zone *z, int open)
{
	uint8_t m[8];

	(void)z;
	memset(m, 0, sizeof(m));
	message(m, 0x0CB, sizeof(m), 0);
	m[4] = open ? 1 : 2;
	wr16(m + 6, open ? 0 : 1);
	queue(m, sizeof(m));
}

void xi_zone_event_reply(struct xi_zone *z, uint32_t option, int update)
{
	const struct xi_event *e = &z->event;
	uint8_t m[20];

	memset(m, 0, sizeof(m));
	message(m, 0x05B, sizeof(m), 0);
	wr32(m + 4, e->npc);
	wr32(m + 8, option);
	wr16(m + 12, e->index);
	wr16(m + 14, update ? 1 : 0);
	wr16(m + 16, e->zone);
	wr16(m + 18, e->id);
	queue(m, sizeof(m));
}

/*
 * 0x05C: the place +4 (x, height, z), the NPC +0x10, the option +0x14,
 * the zone +0x18, the event +0x1A, the NPC's index +0x1C, the update
 * (1) +0x1E and the turn +0x1F
 */
void xi_zone_event_place(struct xi_zone *z, uint32_t option, const float pos[3],
			 uint8_t dir)
{
	const struct xi_event *e = &z->event;
	uint8_t m[32];

	memset(m, 0, sizeof(m));
	message(m, 0x05C, sizeof(m), 0);
	for (int i = 0; i < 3; ++i)
		memcpy(m + 4 + 4 * i, &pos[i], 4);
	wr32(m + 0x10, e->npc);
	wr32(m + 0x14, option);
	wr16(m + 0x18, e->zone);
	wr16(m + 0x1A, e->id);
	wr16(m + 0x1C, e->index);
	m[0x1E] = 1;
	m[0x1F] = dir;
	queue(m, sizeof(m));
}

void xi_zone_event_text(struct xi_zone *z, const char text[16])
{
	const struct xi_event *e = &z->event;
	uint8_t m[28];

	memset(m, 0, sizeof(m));
	message(m, 0x060, sizeof(m), 0);
	wr32(m + 4, e->npc);
	wr16(m + 8, e->index);
	memcpy(m + 12, text, 16);
	queue(m, sizeof(m));
}

void xi_zone_logout(struct xi_zone *z)
{
	uint8_t m[8];

	(void)z;
	/* the kind at +6: 1 for /logout, 3 for /shutdown */
	memset(m, 0, sizeof(m));
	message(m, 0x0E7, sizeof(m), 0);
	m[6] = 3;
	queue(m, sizeof(m));
}

void xi_zone_stop(struct xi_zone *z)
{
	xi_udp_close(z->sock);
	z->sock = -1;
}
