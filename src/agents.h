/* agents.h - what the controller keeps about agents, next to the journal
 *
 *   keys/controller.key          the controller's Noise key: private key in hex (0600)
 *   keys/controller.pub          its public key in hex
 *   keys/tokens/ID               one-time enrollment tokens: psk, node, expiry
 *   agents/GROUP.INDEX.pub       an enrolled agent's public key in hex
 *   agents/GROUP.INDEX.facts     facts it last reported, "path = value" lines
 *   agents/GROUP.INDEX.seen      when it last connected, and from where
 */
#ifndef CNC_AGENTS_H
#define CNC_AGENTS_H

#include "model.h"

#include <stdint.h>

#define TOKEN_TTL 900 /* seconds */

/* create: make the key if there is none; -1 with *err */
int controller_key(const char *store, uint8_t priv[32], uint8_t pub[32], int create, char **err);

/* a token for one node; returns 0, fills id and psk */
int token_create(const char *store, const char *group, int index, int ttl, uint8_t id[8], uint8_t psk[32],
                 char **err);
/* 0: found and not expired; fills psk, *group (malloc'd), *index */
int token_lookup(const char *store, const uint8_t id[8], uint8_t psk[32], char **group, int *index);
/* takes the token, so it works once: 0 if this caller got it */
int token_claim(const char *store, const uint8_t id[8]);
/* "id-hex" + "psk-hex", 80 characters; parse returns -1 on a malformed token */
void token_format(const uint8_t id[8], const uint8_t psk[32], char out[81]);
int token_parse(const char *s, uint8_t id[8], uint8_t psk[32]);

int agent_key_save(const char *store, const char *group, int index, const uint8_t pub[32], char **err);
/* the node with this key: 0 found, -1 not */
int agent_find(const char *store, const uint8_t pub[32], char **group, int *index);
/* 0 and pub filled if the node has an enrolled key */
int agent_key(const char *store, const char *group, int index, uint8_t pub[32]);

/* "path = value" lines; -1 if the file is missing */
int facts_read(const char *path, strv_t *paths, strv_t *values);
char *facts_format(const strv_t *paths, const strv_t *values);
/* a reported fact must be a plain path and a plain value */
int fact_ok(const char *path, const char *value);
/* loads every agent's facts into its node */
void facts_attach(cluster_t *c, const char *store);

char *agent_file(const char *store, const char *group, int index, const char *ext);

#endif
