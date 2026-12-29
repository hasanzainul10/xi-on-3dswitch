/*
 * The 3DS's sign-in and zone (session.c), shared by xinet.3dsx and the
 * zone viewer: the settings and files in NET_DIR (net_main.c lists them).
 */
#pragma once

#include "xinet.h"

#define NET_DIR "sdmc:/3ds/xinet"

struct net_settings {
	char server[128];
	char version[16];
	int loader[3];
};

/* NET_DIR/net.txt, written with CatsEyeXI's settings when there is none */
void net_settings(struct net_settings *s);
/* The server's address and ports; 0 when its name does not resolve */
int net_server(struct xi_server *server, const struct net_settings *s);
/* NET_DIR/compress.dat; 0 when it is not there */
int net_huffman(struct xi_huffman *h);

/*
 * A profile: its name, its server, the character it enters with (its
 * place in the account's list), the game's and the loader's versions it
 * signs in with (net.txt's when empty or 0), and the data set its game
 * build's files are in (datadir.h; empty for the main set), and for a
 * visit to a friend's world, the key its server must have (xi_tls_pin).
 * Kept in NET_DIR/profiles.txt as label|server|character|version|loader|
 * set|pin lines; profile k's sign-in is account.bin for the first,
 * account<k>.bin after.
 */
#define NET_PROFILES 8
struct net_profile {
	char label[32];
	char server[128];
	int character;
	char version[16];
	int loader[3];
	char set[16];
	char pin[64];
	/*
	 * a visit's: the Forever Offline world it left, whose service
	 * answers there and not here
	 */
	char home[128];
};

/*
 * The profiles, no more than most of them: how many. With none kept, the
 * first is made from net.txt's server, with account.bin's sign-in, and
 * when that server is not CatsEyeXI's, CatsEyeXI's follows, not signed in.
 */
int net_profiles(struct net_profile *p, int most);
void net_profiles_save(const struct net_profile *p, int n);
/* A new profile's name and server, typed in; 0 when cancelled */
int net_profile_new(struct net_profile *p);
/*
 * A profile from a sign-in code's text (tools/forever_offline_server.py's
 * sign_in_line): "XI3DS2|label|server|version|a.b.c|set|name|password",
 * or "XI3DS1|label|server|version|a.b.c|name|password" with no set. The
 * password is last so it may hold a "|". 1, with the name and password,
 * or 0 when the text is not one.
 */
int net_profile_from_code(const char *text, struct net_profile *p, char *user,
			  size_t usern, char *password, size_t passwordn);
/* Profile p's versions and set, typed over its own; 0 when cancelled */
int net_profile_versions(struct net_profile *p);
/* Profile k's sign-in file */
void net_account_path(int k, char *path, size_t n);
/*
 * Signs in to profile p's server with its sign-in (profile k's), or one
 * typed in when there is none (kept when asked), and lists the
 * characters. 1, or 0 with a message in err.
 */
int net_signin(struct xi_login *l, const struct net_profile *p, int k,
	       char *err, size_t errn);
/*
 * Whether the server signed in to runs XI: Forever Offline's service
 * (xifo.h), as xifo_hello answers, and one request to it with that
 * sign-in: as xifo_ask.
 */
int net_xifo_up(const struct xi_login *l);
/* whether that service has the feature its hello names */
int net_xifo_has(const char *feature);
/* why the last check or request found no service */
const char *net_xifo_why(void);
/*
 * Signs in again with the last sign-in: the server lists the characters
 * only as a sign-in starts, so one the service made shows after this
 */
int net_signin_again(struct xi_login *l, char *err, size_t errn);
int net_xifo(const struct xi_login *l, const char *fields, char *reply,
	     size_t n, char *err, size_t errn);
/*
 * The home PC's service, for a visit's profile: home is the home
 * world's address, and the request carries the home profile's sign-in.
 * As xifo_hello (with ip set) and xifo_ask; 0 when home does not
 * resolve.
 */
int net_xifo_home_up(const char *home, uint32_t *ip);
int net_xifo_at(uint32_t ip, const char *user, const char *password,
		const char *fields, char *reply, size_t n, char *err,
		size_t errn);
/* Picks character which and enters its zone; 1, or 0 with a message */
int net_enter(struct xi_login *l, struct xi_zone *z, const struct xi_huffman *h,
	      int which, char *err, size_t errn);
/*
 * Signs in with the first profile and enters with its character, as
 * net_signin and net_enter: 1, or 0 with a message in err.
 */
int net_join(struct xi_login *l, struct xi_zone *z, const struct xi_huffman *h,
	     char *err, size_t errn);
