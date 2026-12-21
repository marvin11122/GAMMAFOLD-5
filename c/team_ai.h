/*
 * GammaFold 5 — native team-AI core API.
 *
 * The C layer owns the agent registry, prompt construction and JSON request
 * formatting. The hot hashing primitives live in asm/mix64.asm. The same
 * shared library (build/libgammafold.so) is loaded by the Common Lisp
 * orchestrator through SB-ALIEN.
 */
#ifndef GAMMAFOLD5_TEAM_AI_H
#define GAMMAFOLD5_TEAM_AI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GF5_AGENT_COUNT 4u
#define GF5_TEAM_STAGE_COUNT 5u
#define GF5_VERSION "1.0.0"

#define GF5_DEFAULT_LLM_URL "http://127.0.0.1:8080"
#define GF5_DEFAULT_LLM_MODEL "gemma4-beast"
#define GF5_DEFAULT_MAX_TOKENS 512

typedef struct {
    const char *id;
    const char *name;
    const char *role;
    const char *color;
    const char *system_instruction;
} gf5_agent_t;

extern const gf5_agent_t gf5_agents[GF5_AGENT_COUNT];
extern const char *const gf5_team_stages[GF5_TEAM_STAGE_COUNT];

/* ---- x86-64 assembly primitives (asm/mix64.asm) ---- */
uint64_t gf5_fnv1a64(const uint8_t *data, size_t len);
uint64_t gf5_mix64(uint64_t x);

/* ---- C orchestration / FFI surface ---- */
uint32_t gf5_agent_count(void);
uint32_t gf5_team_stage_count(void);
const char *gf5_version(void);

const char *gf5_agent_id(uint32_t index);
const char *gf5_agent_name(uint32_t index);
const char *gf5_agent_role(uint32_t index);
const char *gf5_agent_color(uint32_t index);
const char *gf5_agent_instruction(uint32_t index);
const char *gf5_team_stage(uint32_t index);

const gf5_agent_t *gf5_agent_by_id(const char *id);
const gf5_agent_t *gf5_agent_by_index(uint32_t index);

uint64_t gf5_fnv1a64_str(const char *prompt);
uint64_t gf5_hash_prompt(const char *prompt);
uint32_t gf5_route_index(const char *prompt);
const gf5_agent_t *gf5_route_agent(const char *prompt);

/*
 * Caller-owned buffer formatters.
 * Each returns the number of bytes required excluding the terminating NUL.
 * If out != NULL and out_size > 0, writes a NUL-terminated prefix that fits.
 */
size_t gf5_format_system_prompt(const char *agent_id, int team_mode, int verbose,
                                char *out, size_t out_size);
size_t gf5_format_hash_report(const char *prompt, char *out, size_t out_size);
size_t gf5_format_request_json(const char *agent_id, const char *prompt,
                               int team_mode, int verbose,
                               const char *provider, const char *model,
                               char *out, size_t out_size);

/* OpenAI-compatible /v1/chat/completions payload for llama.cpp. */
size_t gf5_format_chat_json(const char *agent_id, const char *prompt,
                            int team_mode, int verbose,
                            const char *model, int max_tokens,
                            double temperature,
                            char *out, size_t out_size);

/* Same payload with an explicit system prompt (orchestrator stages). */
size_t gf5_format_chat_json_raw(const char *system_prompt,
                                const char *user_prompt,
                                const char *model, int max_tokens,
                                double temperature,
                                char *out, size_t out_size);

/*
 * Blocking llama.cpp HTTP client (POSIX sockets, no external library).
 * POSTs gf5_format_chat_json() to <url>/v1/chat/completions and returns a
 * malloc'd string: raw JSON when raw_json != 0, otherwise the decoded
 * choices[0].message.content. Returns NULL on error and fills err.
 */
char *gf5_llm_ask(const char *url, const char *model, const char *agent_id,
                  const char *prompt, int team_mode, int verbose,
                  int max_tokens, double temperature, int raw_json,
                  char *err, size_t err_size);

/* Explicit-system-prompt llama.cpp call used by staged orchestration. */
char *gf5_llm_ask_raw(const char *url, const char *model,
                      const char *system_prompt, const char *user_prompt,
                      int max_tokens, double temperature, int raw_json,
                      char *err, size_t err_size);

/* Buffer variant for FFI callers (e.g. Common Lisp / SB-ALIEN). Returns 0 on
 * success, -1 on error. *out_len receives the produced length. */
int gf5_llm_ask_buf(const char *url, const char *model, const char *agent_id,
                    const char *prompt, int team_mode, int verbose,
                    int max_tokens, double temperature, int raw_json,
                    char *out, size_t out_size, size_t *out_len,
                    char *err, size_t err_size);

/* ------------------------------------------------------------------------- */
/* Staged native orchestrator (gf5_orchestrator.c)                           */
/* ------------------------------------------------------------------------- */

#define GF5_ARTIFACT_SCHEMA_VERSION 1
#define GF5_ARTIFACT_MAX_BYTES (2u * 1024u * 1024u)
#define GF5_RUN_DEFAULT_MAX_TOKENS 2048

/*
 * Execute (or resume) the real five-stage GammaFold 5 pipeline.
 *
 * provider: "mock" (deterministic, offline) or "llama" (llama.cpp /v1).
 * run_dir : base directory; the run journal lives in <run_dir>/<run_id>/.
 * request : immutable original user request (max 64 KiB).
 * resume  : validate the persisted prefix and continue without rerunning
 *           already validated stages.
 * retries : bounded retries for retryable provider failures (0..8).
 *
 * Output is a deterministic report (stage lines, digests, QA count, final
 * run_status) suitable for C/Common Lisp differential checks. Returns 0 when
 * the orchestration reached a final QA verdict (pass, needs_revision or fail)
 * and -1 on validation/provider/journal errors. On error, out contains the
 * report produced so far and err describes the failure.
 */
int gf5_run_buf(const char *provider, const char *run_id, const char *run_dir,
                const char *request, const char *url, const char *model,
                int max_tokens, double temperature, int resume, int retries,
                int verbose, char *out, size_t out_size, size_t *out_len,
                char *err, size_t err_size);

#ifdef __cplusplus
}
#endif

#endif /* GAMMAFOLD5_TEAM_AI_H */
