#include "debug_client.h"
#include <cstring>

void PrintUsage() {
    printf("Usage: debug_client [options]\n");
    printf("\n");
    printf("Modes:\n");
    printf("  --debug                Interactive command line (default)\n");
    printf("  --stress               Run stress test\n");
    printf("  --bot                  Run bot simulation\n");
    printf("\n");
    printf("Options:\n");
    printf("  --ip <addr>            Server IP (default: 127.0.0.1)\n");
    printf("  --port <port>          Server port (default: 9003)\n");
    printf("  --uid <uid>            Default UID (default: 10001)\n");
    printf("  --users <count>        User count for stress/bot (default: 1)\n");
    printf("  --script <file>        Command script file for stress mode\n");
    printf("  --botcfg <file>        Bot config file for bot mode\n");
    printf("\n");
    printf("Debug mode commands:\n");
    printf("  <cmd> [json_params]    Send command (e.g. upgrade_building {\"id\":1})\n");
    printf("  :uid <new_uid>         Switch UID\n");
    printf("  :quit                  Exit\n");
    printf("\n");
    printf("Script file format (one command per line):\n");
    printf("  # comment\n");
    printf("  upgrade_building {\"building_id\":1}\n");
    printf("  train_soldier {\"type\":1,\"count\":100}\n");
    printf("\n");
    printf("Bot config format:\n");
    printf("  # cmd weight min_ms max_ms [params]\n");
    printf("  upgrade_building 3 2000 5000 {\"building_id\":1}\n");
    printf("  train_soldier 2 3000 8000 {\"type\":1}\n");
}

int main(int argc, char* argv[]) {
    ice::Logger::Instance().SetName("client");

    ice::DebugClient::Config cfg;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--debug") == 0) cfg.mode = "debug";
        else if (strcmp(argv[i], "--stress") == 0) cfg.mode = "stress";
        else if (strcmp(argv[i], "--bot") == 0) cfg.mode = "bot";
        else if (strcmp(argv[i], "--ip") == 0 && i+1 < argc) cfg.server_ip = argv[++i];
        else if (strcmp(argv[i], "--port") == 0 && i+1 < argc) cfg.server_port = (uint16_t)atoi(argv[++i]);
        else if (strcmp(argv[i], "--uid") == 0 && i+1 < argc) cfg.default_uid = atoll(argv[++i]);
        else if (strcmp(argv[i], "--users") == 0 && i+1 < argc) cfg.stress_user_count = atoi(argv[++i]);
        else if (strcmp(argv[i], "--script") == 0 && i+1 < argc) cfg.script_file = argv[++i];
        else if (strcmp(argv[i], "--botcfg") == 0 && i+1 < argc) cfg.bot_config_file = argv[++i];
        else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            PrintUsage();
            return 0;
        }
    }

    ice::DebugClient client;
    return client.Run(cfg);
}
