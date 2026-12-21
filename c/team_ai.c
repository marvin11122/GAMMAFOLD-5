#include "team_ai.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Agent registry — port of AGENTS[] from TEAM-AI/services/geminiService.ts   */
/* ------------------------------------------------------------------------- */

const gf5_agent_t gf5_agents[GF5_AGENT_COUNT] = {
    {
        "architect",
        "Architect",
        "Structure & Scale",
        "text-gammaBlue",
        "You are the Lead Architect. Focus on solid project structure, best practices, clean code, and functionality. Prefer clear, modular code."
    },
    {
        "designer",
        "Gamma Artist",
        "Visuals & Motion",
        "text-gammaRed",
        "You are a World-Class UI/UX Designer. Focus heavily on aesthetics, animations, gradients, glassmorphism, and Google Gamma colors (Blue, Red, Yellow, Green). Make it look premium."
    },
    {
        "engineer",
        "Engineer",
        "Logic & Speed",
        "text-gammaGreen",
        "You are a Senior Software Engineer. Focus on algorithm efficiency, error handling, edge cases, and robust JavaScript/TypeScript logic."
    },
    {
        "minimalist",
        "Zen Master",
        "Clean & Simple",
        "text-gammaYellow",
        "You are a Minimalist Developer. Write the absolute minimum code required to achieve the goal. Keep it simple, clean, and lightweight."
    }
};

const char *const gf5_team_stages[GF5_TEAM_STAGE_COUNT] = {
    "Product Owner",
    "Architect",
    "Designer",
    "Developer",
    "QA Specialist"
};

/* ------------------------------------------------------------------------- */
/* Small dynamic string buffer                                                */
/* ------------------------------------------------------------------------- */

typedef struct {
    char *data;
    size_t len;
    size_t cap;
    int oom;
} strbuf_t;

static void sb_init(strbuf_t *sb) {
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
    sb->oom = 0;
}

static void sb_free(strbuf_t *sb) {
    free(sb->data);
    sb_init(sb);
}

static void sb_reserve(strbuf_t *sb, size_t extra) {
    size_t need;
    size_t ncap;
    char *grown;

    if (sb->oom) {
        return;
    }
    if (extra > SIZE_MAX - sb->len - 1) {
        sb->oom = 1;
        return;
    }
    need = sb->len + extra + 1;
    if (need <= sb->cap) {
        return;
    }
    ncap = sb->cap ? sb->cap : 256;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2) {
            ncap = need;
            break;
        }
        ncap *= 2;
    }
    grown = (char *)realloc(sb->data, ncap);
    if (!grown) {
        sb->oom = 1;
        return;
    }
    sb->data = grown;
    sb->cap = ncap;
}

static void sb_append_n(strbuf_t *sb, const char *s, size_t n) {
    sb_reserve(sb, n);
    if (sb->oom) {
        return;
    }
    if (n > 0) {
        memcpy(sb->data + sb->len, s, n);
    }
    sb->len += n;
    sb->data[sb->len] = '\0';
}

static void sb_append(strbuf_t *sb, const char *s) {
    sb_append_n(sb, s, strlen(s));
}

static void sb_append_c(strbuf_t *sb, char c) {
    sb_append_n(sb, &c, 1);
}

static void sb_append_fmt(strbuf_t *sb, const char *fmt, ...) {
    char tmp[256];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) {
        sb->oom = 1;
        return;
    }
    if ((size_t)n < sizeof(tmp)) {
        sb_append_n(sb, tmp, (size_t)n);
        return;
    }

    {
        char *big = (char *)malloc((size_t)n + 1);
        if (!big) {
            sb->oom = 1;
            return;
        }
        va_start(ap, fmt);
        vsnprintf(big, (size_t)n + 1, fmt, ap);
        va_end(ap);
        sb_append_n(sb, big, (size_t)n);
        free(big);
    }
}

static void sb_json_string(strbuf_t *sb, const char *s) {
    const unsigned char *p = (const unsigned char *)(s ? s : "");

    sb_append_c(sb, '"');
    for (; *p; ++p) {
        switch (*p) {
        case '"':  sb_append(sb, "\\\""); break;
        case '\\': sb_append(sb, "\\\\"); break;
        case '\b': sb_append(sb, "\\b"); break;
        case '\f': sb_append(sb, "\\f"); break;
        case '\n': sb_append(sb, "\\n"); break;
        case '\r': sb_append(sb, "\\r"); break;
        case '\t': sb_append(sb, "\\t"); break;
        default:
            if (*p < 0x20) {
                sb_append_fmt(sb, "\\u%04x", (unsigned)*p);
            } else {
                sb_append_c(sb, (char)*p);
            }
            break;
        }
    }
    sb_append_c(sb, '"');
}

static size_t sb_emit(const strbuf_t *sb, char *out, size_t out_size) {
    size_t required = sb->len;

    if (out && out_size > 0) {
        size_t n = required;
        if (n > out_size - 1) {
            n = out_size - 1;
        }
        if (n > 0 && sb->data) {
            memcpy(out, sb->data, n);
        }
        out[n] = '\0';
    }
    return required;
}

/* ------------------------------------------------------------------------- */
/* Registry accessors                                                        */
/* ------------------------------------------------------------------------- */

const char *gf5_version(void) {
    return GF5_VERSION;
}

uint32_t gf5_agent_count(void) {
    return GF5_AGENT_COUNT;
}

uint32_t gf5_team_stage_count(void) {
    return GF5_TEAM_STAGE_COUNT;
}

const char *gf5_agent_id(uint32_t index) {
    return index < GF5_AGENT_COUNT ? gf5_agents[index].id : NULL;
}

const char *gf5_agent_name(uint32_t index) {
    return index < GF5_AGENT_COUNT ? gf5_agents[index].name : NULL;
}

const char *gf5_agent_role(uint32_t index) {
    return index < GF5_AGENT_COUNT ? gf5_agents[index].role : NULL;
}

const char *gf5_agent_color(uint32_t index) {
    return index < GF5_AGENT_COUNT ? gf5_agents[index].color : NULL;
}

const char *gf5_agent_instruction(uint32_t index) {
    return index < GF5_AGENT_COUNT ? gf5_agents[index].system_instruction : NULL;
}

const char *gf5_team_stage(uint32_t index) {
    return index < GF5_TEAM_STAGE_COUNT ? gf5_team_stages[index] : NULL;
}

const gf5_agent_t *gf5_agent_by_id(const char *id) {
    uint32_t i;

    if (!id) {
        return NULL;
    }
    for (i = 0; i < GF5_AGENT_COUNT; i++) {
        if (strcmp(gf5_agents[i].id, id) == 0) {
            return &gf5_agents[i];
        }
    }
    return NULL;
}

const gf5_agent_t *gf5_agent_by_index(uint32_t index) {
    return index < GF5_AGENT_COUNT ? &gf5_agents[index] : NULL;
}

/* ------------------------------------------------------------------------- */
/* Hashing & deterministic routing (hot path in asm/mix64.asm)               */
/* ------------------------------------------------------------------------- */

uint64_t gf5_fnv1a64_str(const char *prompt) {
    const char *p = prompt ? prompt : "";
    return gf5_fnv1a64((const uint8_t *)p, strlen(p));
}

uint64_t gf5_hash_prompt(const char *prompt) {
    return gf5_mix64(gf5_fnv1a64_str(prompt));
}

uint32_t gf5_route_index(const char *prompt) {
    return (uint32_t)(gf5_hash_prompt(prompt) % GF5_AGENT_COUNT);
}

const gf5_agent_t *gf5_route_agent(const char *prompt) {
    return &gf5_agents[gf5_route_index(prompt)];
}

/* ------------------------------------------------------------------------- */
/* Prompt construction — mirror of geminiService.ts                           */
/* ------------------------------------------------------------------------- */

static void append_json_schema(strbuf_t *sb) {
    sb_append(sb, "JSON SCHEMA:\n");
    sb_append(sb, "{\n");
    sb_append(sb, "  \"explanation\": \"string (markdown)\",\n");
    sb_append(sb, "  \"files\": [\n");
    sb_append(sb, "    { \"name\": \"string\", \"content\": \"string\", \"language\": \"string\" }\n");
    sb_append(sb, "  ]\n");
    sb_append(sb, "}\n");
}

static void build_system_prompt(strbuf_t *sb, const char *agent_id,
                                int team_mode, int verbose) {
    const gf5_agent_t *agent = gf5_agent_by_id(agent_id);

    if (!agent) {
        agent = &gf5_agents[0];
    }

    if (team_mode) {
        sb_append(sb, "You are the \"GammaFold 5\", an elite autonomous development team working in unison inside a single model.\n\n");
        sb_append(sb, "THE TEAM ROLES (Internal Simulation):\n");
        sb_append(sb, "1. [PRODUCT OWNER]: Analyzing user requirements.\n");
        sb_append(sb, "2. [ARCHITECT]: Determining structure (Tailwind, Lucide, React/Vanilla).\n");
        sb_append(sb, "3. [DESIGNER]: Enforcing \"Google Gamma Glass\" aesthetic (Neon Blue/Red/Yellow/Green, Dark Mode, Glassmorphism).\n");
        sb_append(sb, "4. [DEVELOPER]: Writing the code.\n");
        sb_append(sb, "5. [QA SPECIALIST]: Verifying JSON validity and file completeness.\n\n");
        sb_append(sb, "GOAL: Synthesize the combined output into a SINGLE JSON response.\n\n");
        sb_append(sb, "STRICT OUTPUT RULES:\n");
        sb_append(sb, "1. Generate a COMPLETE, runnable web project.\n");
        sb_append(sb, "2. Start with 'index.html'.\n");
        sb_append(sb, "3. Use Tailwind CSS via CDN.\n");
        sb_append(sb, "4. OUTPUT FORMAT: JSON ONLY. No markdown code fences around the JSON.\n\n");
        append_json_schema(sb);
        if (verbose) {
            sb_append(sb, "5. Provide a detailed explanation of architectural choices.\n");
        }
    } else {
        sb_append(sb, "You are VibeCode, elite AI. Persona: ");
        sb_append(sb, agent->name);
        sb_append(sb, " (");
        sb_append(sb, agent->role);
        sb_append(sb, ").\n");
        sb_append(sb, agent->system_instruction);
        sb_append(sb, "\n\n");
        sb_append(sb, "STRICT OUTPUT RULES:\n");
        sb_append(sb, "1. Generate a COMPLETE, runnable web project.\n");
        sb_append(sb, "2. Start with 'index.html'.\n");
        sb_append(sb, "3. Use Tailwind CSS via CDN.\n");
        sb_append(sb, "4. OUTPUT FORMAT: JSON ONLY. No markdown code fences around the JSON.\n\n");
        append_json_schema(sb);
    }
}

size_t gf5_format_system_prompt(const char *agent_id, int team_mode, int verbose,
                                char *out, size_t out_size) {
    strbuf_t sb;
    size_t n;

    sb_init(&sb);
    build_system_prompt(&sb, agent_id, team_mode, verbose);
    n = sb_emit(&sb, out, out_size);
    sb_free(&sb);
    return n;
}

size_t gf5_format_hash_report(const char *prompt, char *out, size_t out_size) {
    const char *p = prompt ? prompt : "";
    uint64_t fnv = gf5_fnv1a64_str(p);
    uint64_t mixed = gf5_mix64(fnv);
    uint32_t route = (uint32_t)(mixed % GF5_AGENT_COUNT);
    strbuf_t sb;
    size_t n;

    sb_init(&sb);
    sb_append_fmt(&sb,
                  "fnv1a64=0x%016llx mix64=0x%016llx route_index=%u route_id=%s\n",
                  (unsigned long long)fnv,
                  (unsigned long long)mixed,
                  (unsigned)route,
                  gf5_agents[route].id);
    n = sb_emit(&sb, out, out_size);
    sb_free(&sb);
    return n;
}

size_t gf5_format_request_json(const char *agent_id, const char *prompt,
                               int team_mode, int verbose,
                               const char *provider, const char *model,
                               char *out, size_t out_size) {
    const gf5_agent_t *agent = gf5_agent_by_id(agent_id);
    const char *provider_s;
    const char *model_s;
    const char *user_prompt;
    uint64_t fnv;
    uint64_t mixed;
    uint32_t route;
    strbuf_t sys;
    strbuf_t full;
    strbuf_t req;
    size_t n;

    if (!agent) {
        agent = &gf5_agents[0];
    }
    provider_s = (provider && *provider) ? provider : "gemini";
    model_s = (model && *model) ? model : "gemini-2.5-flash";
    user_prompt = prompt ? prompt : "";
    fnv = gf5_fnv1a64_str(user_prompt);
    mixed = gf5_mix64(fnv);
    route = (uint32_t)(mixed % GF5_AGENT_COUNT);

    sb_init(&sys);
    build_system_prompt(&sys, agent->id, team_mode, verbose);

    sb_init(&full);
    sb_append(&full, sys.data ? sys.data : "");
    sb_append(&full, "\n\nNo existing files.\n\nUser Request: ");
    sb_append(&full, user_prompt);

    sb_init(&req);
    sb_append(&req, "{\n");
    sb_append(&req, "  \"version\": ");
    sb_json_string(&req, GF5_VERSION);
    sb_append(&req, ",\n");
    sb_append(&req, "  \"provider\": ");
    sb_json_string(&req, provider_s);
    sb_append(&req, ",\n");
    sb_append(&req, "  \"model\": ");
    sb_json_string(&req, model_s);
    sb_append(&req, ",\n");
    sb_append(&req, "  \"agent_id\": ");
    sb_json_string(&req, agent->id);
    sb_append(&req, ",\n");
    sb_append(&req, "  \"agent_name\": ");
    sb_json_string(&req, agent->name);
    sb_append(&req, ",\n");
    sb_append(&req, "  \"team_mode\": ");
    sb_append(&req, team_mode ? "true" : "false");
    sb_append(&req, ",\n");
    sb_append(&req, "  \"verbose\": ");
    sb_append(&req, verbose ? "true" : "false");
    sb_append(&req, ",\n");
    sb_append_fmt(&req, "  \"fnv1a64\": \"0x%016llx\",\n",
                  (unsigned long long)fnv);
    sb_append_fmt(&req, "  \"hash64\": \"0x%016llx\",\n",
                  (unsigned long long)mixed);
    sb_append_fmt(&req, "  \"route_index\": %u,\n", (unsigned)route);
    sb_append(&req, "  \"route_id\": ");
    sb_json_string(&req, gf5_agents[route].id);
    sb_append(&req, ",\n");
    sb_append(&req, "  \"system_instruction\": ");
    sb_json_string(&req, sys.data ? sys.data : "");
    sb_append(&req, ",\n");
    sb_append(&req, "  \"user_prompt\": ");
    sb_json_string(&req, user_prompt);
    sb_append(&req, ",\n");
    sb_append(&req, "  \"file_context\": \"No existing files.\",\n");
    sb_append(&req, "  \"full_prompt\": ");
    sb_json_string(&req, full.data ? full.data : "");
    sb_append(&req, "\n}\n");

    n = sb_emit(&req, out, out_size);
    sb_free(&req);
    sb_free(&full);
    sb_free(&sys);
    return n;
}

size_t gf5_format_chat_json_raw(const char *system_prompt,
                                const char *user_prompt,
                                const char *model, int max_tokens,
                                double temperature,
                                char *out, size_t out_size) {
    const char *model_s = (model && *model) ? model : GF5_DEFAULT_LLM_MODEL;
    const char *user_s = user_prompt ? user_prompt : "";
    const char *sys_s = system_prompt ? system_prompt : "";
    strbuf_t req;
    size_t n;

    if (max_tokens <= 0) {
        max_tokens = GF5_DEFAULT_MAX_TOKENS;
    }

    sb_init(&req);
    sb_append(&req, "{\n");
    sb_append(&req, "  \"model\": ");
    sb_json_string(&req, model_s);
    sb_append(&req, ",\n");
    sb_append(&req, "  \"messages\": [\n");
    sb_append(&req, "    { \"role\": \"system\", \"content\": ");
    sb_json_string(&req, sys_s);
    sb_append(&req, " },\n");
    sb_append(&req, "    { \"role\": \"user\", \"content\": ");
    sb_json_string(&req, user_s);
    sb_append(&req, " }\n");
    sb_append(&req, "  ],\n");
    sb_append(&req, "  \"stream\": false,\n");
    sb_append_fmt(&req, "  \"max_tokens\": %d,\n", max_tokens);
    sb_append_fmt(&req, "  \"temperature\": %g\n", temperature);
    sb_append(&req, "}\n");

    n = sb_emit(&req, out, out_size);
    sb_free(&req);
    return n;
}

size_t gf5_format_chat_json(const char *agent_id, const char *prompt,
                            int team_mode, int verbose,
                            const char *model, int max_tokens,
                            double temperature,
                            char *out, size_t out_size) {
    const gf5_agent_t *agent = gf5_agent_by_id(agent_id);
    strbuf_t sys;
    size_t n;

    if (!agent) {
        agent = &gf5_agents[0];
    }
    sb_init(&sys);
    build_system_prompt(&sys, agent->id, team_mode, verbose);
    n = gf5_format_chat_json_raw(sys.data ? sys.data : "", prompt, model,
                                 max_tokens, temperature, out, out_size);
    sb_free(&sys);
    return n;
}
