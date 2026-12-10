#ifndef QUADRA_AUTH_H
#define QUADRA_AUTH_H

#include "app.h"
#include "http.h"

#define QUADRA_ADMIN_ROLE "admin"
#define QUADRA_SESSION_COOKIE "quadra_session"
#define QUADRA_FIXTURE_COOKIE "quadra_token"
#define QUADRA_TOKEN_PREFIX "qt_"
#define QUADRA_MAX_PASSWORD 1024
#define QUADRA_MAX_AGENT 300
#define QUADRA_SESSION_ID 16

extern const char *const QUADRA_ADMIN_CAN[];

void quadra_auth_random(unsigned char *b, size_t n);
char *quadra_auth_secret(quadra_arena *a, const char *prefix);
const char *quadra_auth_sha(quadra_arena *a, const char *s);
const char *quadra_auth_csrf_for(quadra_arena *a, const char *tok);
int quadra_auth_ct_eq(const char *a, const char *b);
char *quadra_auth_hash(quadra_arena *a, const char *pw);
int quadra_auth_verify(quadra_ctx *x, const char *hash, const char *pw);

void quadra_auth_conf(quadra_app *app);
void quadra_auth_start(quadra_ctx *x);
long long quadra_auth_admin_count(quadra_ctx *x, const char *exclude);
qj *quadra_auth_identify(quadra_ctx *x, quadra_req *r, const char **cookie_tok);
int quadra_auth_csrf_ok(quadra_ctx *x, quadra_req *r, const char *tok);
int quadra_auth_secure(quadra_ctx *x, quadra_req *r);
qj *quadra_auth_roles_of(quadra_ctx *x, const qj *p);

qj *quadra_auth_login(quadra_ctx *x, const char *user, const char *pw, const char *ip, const char *agent, const char **tok, const char **why);
qj *quadra_auth_open_session(quadra_ctx *x, const qj *u, const char *ip, const char *agent, const char **tok);
int quadra_auth_setup_open(quadra_ctx *x);
qj *quadra_auth_setup(quadra_ctx *x, const qj *b, const char *ip, const char *agent, const char **tok);
qj *quadra_auth_policy(quadra_ctx *x);
qj *quadra_auth_set_policy(quadra_ctx *x, const qj *b, const char **detail);
qj *quadra_auth_set_mode(quadra_ctx *x, const qj *mode, const qj *admin, const char *by, const char **was, long long *ended);
int quadra_auth_switchable(quadra_ctx *x);
int quadra_auth_failures(quadra_ctx *x, const char *user, const char *ip, const char **until);
void quadra_auth_unlock(quadra_ctx *x, const char *uid);
const char *quadra_auth_live_sql(quadra_ctx *x, quadra_params *pr);
qj *quadra_auth_sessions(quadra_ctx *x, const char *uid, const char *current, long long size, long long off, long long *total);
long long quadra_auth_end_sessions(quadra_ctx *x, const char *uid, const char *keep);
const char *quadra_auth_end_session(quadra_ctx *x, const char *sid, const char *owner, const char **hash);
const char *quadra_auth_agent(quadra_ctx *x, const char *ua);
void quadra_auth_load(quadra_ctx *x);
void quadra_auth_logout(quadra_ctx *x, const qj *p);
int quadra_auth_locked(quadra_ctx *x, const char *user, const char *ip);
void quadra_auth_check_password(quadra_ctx *x, const qj *pw);
qj *quadra_auth_create(quadra_ctx *x, const qj *b, const char *by);
qj *quadra_auth_get(quadra_ctx *x, const char *uid);
qj *quadra_auth_update(quadra_ctx *x, const char *uid, const qj *b, const char **detail);
void quadra_auth_set_password(quadra_ctx *x, const char *uid, const qj *pw, const char *keep);
qj *quadra_auth_issue_token(quadra_ctx *x, const char *owner, const qj *name, const qj *roles, const qj *days, const char *by, const char **tok);
qj *quadra_auth_user_view(quadra_ctx *x, const qj *u, int locked);
qj *quadra_auth_token_view(quadra_ctx *x, const qj *t);

int quadra_user_main(quadra_ctx *x, int argc, char **argv);

#endif
