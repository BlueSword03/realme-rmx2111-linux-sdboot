/*
 * kmsctl —— 向 kms-display 发送绘制命令
 *
 * 用法：
 *   kmsctl rect X Y W H RRGGBB
 *   kmsctl text X Y SCALE "内容"
 *   kmsctl clear [RRGGBB]
 *   kmsctl diag                  回读显存，诊断合成器状态
 *   kmsctl raw "任意命令"         原样透传（调试用）
 *   kmsctl quit
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr,
            "用法:\n"
            "  kmsctl rect X Y W H RRGGBB\n"
            "  kmsctl text X Y SCALE \"内容\"\n"
            "  kmsctl clear [RRGGBB]\n"
            "  kmsctl quit\n");
        return 1;
    }

    char cmd[512] = {0};
    if (strcmp(argv[1], "rect") == 0 && argc >= 7) {
        snprintf(cmd, sizeof(cmd), "rect %s %s %s %s %s",
                 argv[2], argv[3], argv[4], argv[5], argv[6]);
    } else if (strcmp(argv[1], "text") == 0 && argc >= 6) {
        snprintf(cmd, sizeof(cmd), "text %s %s %s %s",
                 argv[2], argv[3], argv[4], argv[5]);
    } else if (strcmp(argv[1], "clear") == 0) {
        snprintf(cmd, sizeof(cmd), "clear %s", argc > 2 ? argv[2] : "000000");
    } else if (strcmp(argv[1], "diag") == 0) {
        snprintf(cmd, sizeof(cmd), "diag");
    } else if (strcmp(argv[1], "raw") == 0 && argc >= 3) {
        /* 原样透传：kmsctl raw "rect 0 2060 1080 320 FF0000" */
        snprintf(cmd, sizeof(cmd), "%s", argv[2]);
    } else {
        fprintf(stderr, "参数错误\n");
        return 1;
    }

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return 1; }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, "/tmp/kms.sock", sizeof(addr.sun_path) - 1);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        fprintf(stderr, "连接 /tmp/kms.sock 失败: %m\n");
        fprintf(stderr, "kms-display 在运行吗？\n");
        return 1;
    }

    if (write(fd, cmd, strlen(cmd)) < 0) { perror("write"); close(fd); return 1; }
    close(fd);
    printf("已发送: %s\n", cmd);
    return 0;
}
