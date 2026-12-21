#include "team_ai.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void usage(FILE *f) {
    fprintf(f,
        "gammafold5 %s — native team-AI core (asm + C + Common Lisp + Lean 4)\n"
        "\n"
        "Usage:\n"
        "  gammafold5 version\n"
        "  gammafold5 list\n"
        "  gammafold5 stages\n"
        "  gammafold5 route <prompt...>\n"
        "  gammafold5 hash <prompt...>\n"
        "  gammafold5 prompt [--team] [--verbose] <agent-id>\n"
        "  gammafold5 pipeline <prompt...>\n"
        "  gammafold5 request [--team] [--verbose] <agent-id> <provider> <model> <prompt...>\n"
        "  gammafold5 ask [--team] [--verbose] [--raw] [--agent <id>] [--url URL]\n"
        "                 [--model MODEL] [--max-tokens N] [--temperature T] <prompt...>\n"
        "  gammafold5 run [--provider mock|llama] [--run-dir DIR] [--run-id ID]\n"
        "                 [--resume] [--retries N] [--url URL] [--model MODEL]\n"
        "                 [--max-tokens N] [--temperature T] [--verbose] <request...>\n"
        "  gammafold5 selftest\n"
        "\n"
        "ask talks to llama.cpp (default %s, model %s).\n"
        "run executes the observable 5-stage pipeline with artifacts and journal.\n"
        "Agents: architect, designer, engineer, minimalist\n",
        GF5_VERSION, GF5_DEFAULT_LLM_URL, GF5_DEFAULT_LLM_MODEL);
}

static char *join_args(int argc, char **argv, int start) {
    size_t total = 1;
    int i;
    char *out;
    size_t pos = 0;

    for (i = start; i < argc; i++) {
        total += strlen(argv[i]);
        if (i > start) {
            total += 1;
        }
    }
    out = (char *)malloc(total);
    if (!out) {
        return NULL;
    }
    out[0] = '\0';
    for (i = start; i < argc; i++) {
        size_t n;
        if (i > start) {
            out[pos++] = ' ';
        }
        n = strlen(argv[i]);
        memcpy(out + pos, argv[i], n);
        pos += n;
    }
    out[pos] = '\0';
    return out;
}

static char *format_prompt(const char *agent, int team, int verbose) {
    size_t need = gf5_format_system_prompt(agent, team, verbose, NULL, 0);
    char *buf = (char *)malloc(need + 1);
    if (!buf) {
        return NULL;
    }
    gf5_format_system_prompt(agent, team, verbose, buf, need + 1);
    return buf;
}

static char *format_request(const char *agent, const char *provider,
                            const char *model, const char *prompt,
                            int team, int verbose) {
    size_t need = gf5_format_request_json(agent, prompt, team, verbose,
                                          provider, model, NULL, 0);
    char *buf = (char *)malloc(need + 1);
    if (!buf) {
        return NULL;
    }
    gf5_format_request_json(agent, prompt, team, verbose, provider, model,
                            buf, need + 1);
    return buf;
}

static char *format_chat(const char *agent, const char *model,
                         const char *prompt, int team, int verbose,
                         int max_tokens, double temperature) {
    size_t need = gf5_format_chat_json(agent, prompt, team, verbose,
                                       model, max_tokens, temperature,
                                       NULL, 0);
    char *buf = (char *)malloc(need + 1);
    if (!buf) {
        return NULL;
    }
    gf5_format_chat_json(agent, prompt, team, verbose, model, max_tokens,
                         temperature, buf, need + 1);
    return buf;
}

static int cmd_list(void) {
    uint32_t i;
    for (i = 0; i < gf5_agent_count(); i++) {
        printf("%u %s %s | %s | %s\n",
               (unsigned)i,
               gf5_agent_id(i),
               gf5_agent_name(i),
               gf5_agent_role(i),
               gf5_agent_color(i));
    }
    return 0;
}

static int cmd_stages(void) {
    uint32_t i;
    for (i = 0; i < gf5_team_stage_count(); i++) {
        printf("%u %s\n", (unsigned)(i + 1), gf5_team_stage(i));
    }
    return 0;
}

static int cmd_route(const char *prompt) {
    uint64_t fnv = gf5_fnv1a64_str(prompt);
    uint64_t mixed = gf5_mix64(fnv);
    uint32_t route = (uint32_t)(mixed % GF5_AGENT_COUNT);
    printf("route_index=%u route_id=%s hash=0x%016llx prompt=%s\n",
           (unsigned)route,
           gf5_agents[route].id,
           (unsigned long long)mixed,
           prompt);
    return 0;
}

static int cmd_hash(const char *prompt) {
    size_t need = gf5_format_hash_report(prompt, NULL, 0);
    char *buf = (char *)malloc(need + 1);
    if (!buf) {
        return 1;
    }
    gf5_format_hash_report(prompt, buf, need + 1);
    fputs(buf, stdout);
    free(buf);
    return 0;
}

/*
 * Stage ownership:
 *   0 Product Owner -> agent 0 (Architect)
 *   1 Architect     -> agent 0 (Architect)
 *   2 Designer      -> agent 1 (Gamma Artist)
 *   3 Developer     -> agent 2 (Engineer)
 *   4 QA Specialist -> agent 3 (Zen Master)
 */
static const uint32_t stage_owner[GF5_TEAM_STAGE_COUNT] = {0, 0, 1, 2, 3};

static int cmd_pipeline(const char *prompt) {
    uint64_t mixed = gf5_hash_prompt(prompt);
    uint32_t route = (uint32_t)(mixed % GF5_AGENT_COUNT);
    const gf5_agent_t *routed = &gf5_agents[route];
    uint32_t i;

    printf("route: %s (%s)\n", routed->id, routed->name);
    for (i = 0; i < GF5_TEAM_STAGE_COUNT; i++) {
        const gf5_agent_t *owner = &gf5_agents[stage_owner[i]];
        printf("[%u/%u] %s -> %s [%s]\n",
               (unsigned)(i + 1),
               (unsigned)GF5_TEAM_STAGE_COUNT,
               gf5_team_stages[i],
               owner->name,
               owner->id);
    }
    return 0;
}

static int check(int cond, const char *name) {
    if (!cond) {
        fprintf(stderr, "selftest FAIL: %s\n", name);
        return 0;
    }
    return 1;
}

static int cmd_selftest(void) {
    int ok = 1;
    char *team_prompt;
    char *single_prompt;
    char *request_json;

    ok &= check(gf5_agent_count() == 4, "agent count");
    ok &= check(gf5_team_stage_count() == 5, "stage count");
    ok &= check(gf5_fnv1a64((const uint8_t *)"", 0) == 0xcbf29ce484222325ULL,
                "fnv1a64 empty");
    ok &= check(gf5_fnv1a64((const uint8_t *)"hello", 5) == 0xa430d84680aabd0bULL,
                "fnv1a64 hello");
    ok &= check(gf5_mix64(0xa430d84680aabd0bULL) == 0x16fe05a1c75bcd0fULL,
                "mix64 hello");
    ok &= check(gf5_route_index("hello") == 3, "route hello -> minimalist");
    ok &= check(strcmp(gf5_route_agent("hello")->id, "minimalist") == 0,
                "route_agent hello");

    team_prompt = format_prompt("architect", 1, 0);
    ok &= check(team_prompt != NULL, "team prompt alloc");
    if (team_prompt) {
        ok &= check(strstr(team_prompt, "\"GammaFold 5\"") != NULL,
                    "team prompt name");
        ok &= check(strstr(team_prompt, "[PRODUCT OWNER]") != NULL,
                    "team prompt product owner");
        ok &= check(strstr(team_prompt, "[ARCHITECT]") != NULL,
                    "team prompt architect");
        ok &= check(strstr(team_prompt, "[DESIGNER]") != NULL,
                    "team prompt designer");
        ok &= check(strstr(team_prompt, "[DEVELOPER]") != NULL,
                    "team prompt developer");
        ok &= check(strstr(team_prompt, "[QA SPECIALIST]") != NULL,
                    "team prompt qa");
        ok &= check(strstr(team_prompt, "No markdown code fences") != NULL,
                    "team prompt json rule");
        ok &= check(strstr(team_prompt, "detailed explanation") == NULL,
                    "team prompt non-verbose");
        free(team_prompt);
    }
    team_prompt = format_prompt("architect", 1, 1);
    ok &= check(team_prompt != NULL &&
                strstr(team_prompt, "detailed explanation") != NULL,
                "team prompt verbose");
    free(team_prompt);

    single_prompt = format_prompt("designer", 0, 0);
    ok &= check(single_prompt != NULL &&
                strstr(single_prompt, "Persona: Gamma Artist (Visuals & Motion)") != NULL &&
                strstr(single_prompt, "glassmorphism") != NULL,
                "single designer prompt");
    free(single_prompt);

    request_json = format_request("architect", "ollama", "llama3",
                                  "say \"hi\"", 0, 0);
    ok &= check(request_json != NULL, "request json alloc");
    if (request_json) {
        ok &= check(strstr(request_json, "\"provider\": \"ollama\"") != NULL,
                    "request provider");
        ok &= check(strstr(request_json, "say \\\"hi\\\"") != NULL,
                    "request json escaping");
        ok &= check(strstr(request_json, "\"team_mode\": false") != NULL,
                    "request team flag");
        free(request_json);
    }

    {
        char *chat_json = format_chat("architect", "gemma4-beast",
                                      "hello \"world\"", 1, 0, 64, 0.7);
        ok &= check(chat_json != NULL, "chat json alloc");
        if (chat_json) {
            ok &= check(strstr(chat_json, "\"model\": \"gemma4-beast\"") != NULL,
                        "chat model");
            ok &= check(strstr(chat_json,
                               "\"role\": \"system\", \"content\":") != NULL,
                        "chat system message");
            ok &= check(strstr(chat_json,
                               "\"role\": \"user\", \"content\": \"hello \\\"world\\\"\"") != NULL,
                        "chat user message");
            ok &= check(strstr(chat_json, "\"stream\": false") != NULL,
                        "chat stream false");
            ok &= check(strstr(chat_json, "\"max_tokens\": 64") != NULL,
                        "chat max_tokens");
            free(chat_json);
        }
    }

    if (ok) {
        printf("selftest: all checks passed\n");
        return 0;
    }
    return 1;
}

int main(int argc, char **argv) {
    const char *cmd;

    if (argc < 2) {
        usage(stdout);
        return 0;
    }
    cmd = argv[1];

    if (strcmp(cmd, "help") == 0 || strcmp(cmd, "--help") == 0 ||
        strcmp(cmd, "-h") == 0) {
        usage(stdout);
        return 0;
    }
    if (strcmp(cmd, "version") == 0) {
        printf("gammafold5 %s\n", gf5_version());
        return 0;
    }
    if (strcmp(cmd, "list") == 0) {
        return cmd_list();
    }
    if (strcmp(cmd, "stages") == 0) {
        return cmd_stages();
    }
    if (strcmp(cmd, "selftest") == 0) {
        return cmd_selftest();
    }
    if (strcmp(cmd, "route") == 0) {
        char *prompt = join_args(argc, argv, 2);
        int rc;
        if (!prompt) {
            return 1;
        }
        rc = cmd_route(prompt);
        free(prompt);
        return rc;
    }
    if (strcmp(cmd, "hash") == 0) {
        char *prompt = join_args(argc, argv, 2);
        int rc;
        if (!prompt) {
            return 1;
        }
        rc = cmd_hash(prompt);
        free(prompt);
        return rc;
    }
    if (strcmp(cmd, "pipeline") == 0) {
        char *prompt = join_args(argc, argv, 2);
        int rc;
        if (!prompt) {
            return 1;
        }
        rc = cmd_pipeline(prompt);
        free(prompt);
        return rc;
    }
    if (strcmp(cmd, "prompt") == 0) {
        int team = 0;
        int verbose = 0;
        int have_agent = 0;
        int bad = 0;
        const char *agent = "architect";
        char *buf;
        int i;

        for (i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--team") == 0) {
                team = 1;
            } else if (strcmp(argv[i], "--verbose") == 0) {
                verbose = 1;
            } else if (argv[i][0] == '-') {
                fprintf(stderr, "gammafold5: unknown option %s\n", argv[i]);
                bad = 1;
            } else if (!have_agent) {
                agent = argv[i];
                have_agent = 1;
            } else {
                fprintf(stderr, "gammafold5: unexpected argument %s\n", argv[i]);
                bad = 1;
            }
        }
        if (bad) {
            return 2;
        }
        buf = format_prompt(agent, team, verbose);
        if (!buf) {
            return 1;
        }
        fputs(buf, stdout);
        free(buf);
        return 0;
    }
    if (strcmp(cmd, "request") == 0) {
        int team = 0;
        int verbose = 0;
        int i = 2;
        const char *agent;
        const char *provider;
        const char *model;
        char *prompt;
        char *buf;

        while (i < argc && argv[i][0] == '-') {
            if (strcmp(argv[i], "--team") == 0) {
                team = 1;
            } else if (strcmp(argv[i], "--verbose") == 0) {
                verbose = 1;
            } else {
                fprintf(stderr, "gammafold5: unknown option %s\n", argv[i]);
                return 2;
            }
            i++;
        }
        if (argc - i < 4) {
            usage(stderr);
            return 2;
        }
        agent = argv[i++];
        provider = argv[i++];
        model = argv[i++];
        prompt = join_args(argc, argv, i);
        if (!prompt) {
            return 1;
        }
        buf = format_request(agent, provider, model, prompt, team, verbose);
        free(prompt);
        if (!buf) {
            return 1;
        }
        fputs(buf, stdout);
        free(buf);
        return 0;
    }

    if (strcmp(cmd, "run") == 0) {
        const char *provider = "mock";
        const char *run_dir = getenv("GF5_RUN_DIR");
        const char *run_id = NULL;
        const char *url = getenv("GF5_LLM_URL");
        const char *model = getenv("GF5_LLM_MODEL");
        int resume = 0;
        int verbose = 0;
        int max_tokens = GF5_RUN_DEFAULT_MAX_TOKENS;
        int retries = 1;
        double temperature = 0.2;
        int i = 2;
        char *request;
        char request_digest_input[19];
        char auto_id[40];
        char *report;
        char err[1024];
        size_t report_len = 0;
        int rc;

        if (!run_dir || !*run_dir) {
            run_dir = "runs";
        }
        if (!url || !*url) {
            url = GF5_DEFAULT_LLM_URL;
        }
        if (!model || !*model) {
            model = GF5_DEFAULT_LLM_MODEL;
        }
        while (i < argc) {
            const char *a = argv[i];

            if (strcmp(a, "--provider") == 0 && i + 1 < argc) {
                provider = argv[i + 1];
                i += 2;
            } else if (strcmp(a, "--run-dir") == 0 && i + 1 < argc) {
                run_dir = argv[i + 1];
                i += 2;
            } else if (strcmp(a, "--run-id") == 0 && i + 1 < argc) {
                run_id = argv[i + 1];
                i += 2;
            } else if (strcmp(a, "--resume") == 0) {
                resume = 1;
                i++;
            } else if (strcmp(a, "--verbose") == 0) {
                verbose = 1;
                i++;
            } else if (strcmp(a, "--url") == 0 && i + 1 < argc) {
                url = argv[i + 1];
                i += 2;
            } else if (strcmp(a, "--model") == 0 && i + 1 < argc) {
                model = argv[i + 1];
                i += 2;
            } else if (strcmp(a, "--retries") == 0 && i + 1 < argc) {
                char *endp = NULL;
                long v = strtol(argv[i + 1], &endp, 10);
                if (!endp || *endp != '\0' || v < 0 || v > 8) {
                    fprintf(stderr, "gammafold5: invalid --retries %s (0..8)\n",
                            argv[i + 1]);
                    return 2;
                }
                retries = (int)v;
                i += 2;
            } else if (strcmp(a, "--max-tokens") == 0 && i + 1 < argc) {
                char *endp = NULL;
                long v = strtol(argv[i + 1], &endp, 10);
                if (!endp || *endp != '\0' || v <= 0 || v > 1000000) {
                    fprintf(stderr, "gammafold5: invalid --max-tokens %s\n",
                            argv[i + 1]);
                    return 2;
                }
                max_tokens = (int)v;
                i += 2;
            } else if (strcmp(a, "--temperature") == 0 && i + 1 < argc) {
                char *endp = NULL;
                double v = strtod(argv[i + 1], &endp);
                if (!endp || *endp != '\0' || v < 0.0 || v > 5.0) {
                    fprintf(stderr, "gammafold5: invalid --temperature %s\n",
                            argv[i + 1]);
                    return 2;
                }
                temperature = v;
                i += 2;
            } else if (a[0] == '-' && a[1] == '-' && strcmp(a, "--") != 0) {
                fprintf(stderr, "gammafold5: unknown option %s\n", a);
                return 2;
            } else if (strcmp(a, "--") == 0) {
                i++;
                break;
            } else {
                break;
            }
        }
        if (i >= argc) {
            fprintf(stderr, "gammafold5: run requires a request\n");
            return 2;
        }
        request = join_args(argc, argv, i);
        if (!request) {
            return 1;
        }
        if (!run_id) {
            uint64_t h = gf5_hash_prompt(request);
            snprintf(request_digest_input, sizeof(request_digest_input),
                     "0x%016llx", (unsigned long long)h);
            snprintf(auto_id, sizeof(auto_id), "run-%s",
                     request_digest_input + 2);
            run_id = auto_id;
        }
        report = (char *)malloc(16384);
        if (!report) {
            free(request);
            return 1;
        }
        err[0] = '\0';
        rc = gf5_run_buf(provider, run_id, run_dir, request, url, model,
                         max_tokens, temperature, resume, retries, verbose,
                         report, 16384, &report_len, err, sizeof(err));
        if (report[0] != '\0') {
            fputs(report, stdout);
        }
        if (rc != 0) {
            fprintf(stderr, "gammafold5: run error: %s\n",
                    err[0] ? err : "unknown error");
        }
        free(report);
        free(request);
        return rc == 0 ? 0 : 1;
    }

    if (strcmp(cmd, "ask") == 0) {
        const char *agent = "architect";
        const char *url = getenv("GF5_LLM_URL");
        const char *model = getenv("GF5_LLM_MODEL");
        int team = 0;
        int verbose = 0;
        int raw = 0;
        int max_tokens = GF5_DEFAULT_MAX_TOKENS;
        double temperature = 0.7;
        int i = 2;
        char *prompt;
        char err[512];
        char *out;
        size_t out_len;

        if (!url || !*url) {
            url = GF5_DEFAULT_LLM_URL;
        }
        if (!model || !*model) {
            model = GF5_DEFAULT_LLM_MODEL;
        }
        while (i < argc) {
            const char *a = argv[i];

            if (strcmp(a, "--team") == 0) {
                team = 1;
                i++;
            } else if (strcmp(a, "--verbose") == 0) {
                verbose = 1;
                i++;
            } else if (strcmp(a, "--raw") == 0) {
                raw = 1;
                i++;
            } else if (strcmp(a, "--agent") == 0 && i + 1 < argc) {
                agent = argv[i + 1];
                i += 2;
            } else if (strcmp(a, "--url") == 0 && i + 1 < argc) {
                url = argv[i + 1];
                i += 2;
            } else if (strcmp(a, "--model") == 0 && i + 1 < argc) {
                model = argv[i + 1];
                i += 2;
            } else if (strcmp(a, "--max-tokens") == 0 && i + 1 < argc) {
                char *endp = NULL;
                long v = strtol(argv[i + 1], &endp, 10);
                if (!endp || *endp != '\0' || v <= 0 || v > 1000000) {
                    fprintf(stderr, "gammafold5: invalid --max-tokens %s\n",
                            argv[i + 1]);
                    return 2;
                }
                max_tokens = (int)v;
                i += 2;
            } else if (strcmp(a, "--temperature") == 0 && i + 1 < argc) {
                char *endp = NULL;
                double v = strtod(argv[i + 1], &endp);
                if (!endp || *endp != '\0' || v < 0.0 || v > 5.0) {
                    fprintf(stderr, "gammafold5: invalid --temperature %s\n",
                            argv[i + 1]);
                    return 2;
                }
                temperature = v;
                i += 2;
            } else if (a[0] == '-' && a[1] == '-') {
                fprintf(stderr, "gammafold5: unknown option %s\n", a);
                return 2;
            } else {
                break;
            }
        }
        if (i >= argc) {
            fprintf(stderr, "gammafold5: ask requires a prompt\n");
            return 2;
        }
        prompt = join_args(argc, argv, i);
        if (!prompt) {
            return 1;
        }
        err[0] = '\0';
        out = gf5_llm_ask(url, model, agent, prompt, team, verbose,
                          max_tokens, temperature, raw, err, sizeof(err));
        free(prompt);
        if (!out) {
            fprintf(stderr, "gammafold5: llama.cpp error: %s\n",
                    err[0] ? err : "unknown error");
            return 1;
        }
        fputs(out, stdout);
        out_len = strlen(out);
        if (out_len == 0 || out[out_len - 1] != '\n') {
            fputc('\n', stdout);
        }
        free(out);
        return 0;
    }

    fprintf(stderr, "gammafold5: unknown command %s\n", cmd);
    usage(stderr);
    return 2;
}
