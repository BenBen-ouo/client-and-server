/* 謝百泓 111316033
程式執行時的操作說明：
執行：./tcpserv01 [server port]
連線成功後可輸入：
ldir             顯示 client 端目前工作目錄內容
dir              取得 server 端目前工作目錄內容
put [檔案名稱]   將 client 端檔案上傳到 server 端
exit             關閉連線並離開 client

符合的評分標準及自評應得分數：
完成 ldir 功能（由 client 端自行列出本地目錄）
完成 put  功能（server 可接收 client 上傳檔案）
完成 dir  功能（server 可回傳 server 端目錄內容）
完成 exit 功能（client 輸入 exit 後關閉連線）
自評：100%

請說明不同的地方或增加的功能：
新增本地目錄列表功能。
新增檔案讀取與上傳功能。
新增與 server 對應的簡單應用層協定。

其他有利於評分的說明：
使用 opendir/readdir 產生目錄內容，沒有直接呼叫 system("ls")，避免 shell injection
put 使用檔案大小控制接收長度，可上傳文字檔或二進位檔
使用 fork 支援多個 client 連線

使用 AI 輔助撰寫。提供的 prompt 摘要：
改寫 npch5 中 tcpserv01.c/tcpcli01.c，使 client 支援 ldir、put、dir、exit
修改過程：
先依講義 TCP echo server 架構設計 server/client 應用層協定，再將 echo 功能改成
DIR 回傳目錄、PUT 接收檔案、EXIT 關閉連線；最後測試
 */

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#define LISTENQ 10
#define MAXLINE 1024
#define FILEBUFSIZE 4096

typedef struct sockaddr SA;

// 保 TCP 資料完整送出，因為 send 不保證一次送完
static int send_all(int fd, const void *buf, size_t len) {
    const char *p = (const char *)buf;
    while (len > 0) {
        ssize_t n = send(fd, p, len, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

// 從 socket 讀取一行指令，讀到 \n 為止
static ssize_t read_line(int fd, char *buf, size_t maxlen) {
    size_t i = 0;
    while (i + 1 < maxlen) {
        char c;
        ssize_t n = recv(fd, &c, 1, 0);
        if (n == 1) {
            buf[i++] = c;
            if (c == '\n') break;
        } else if (n == 0) {
            if (i == 0) return 0;
            break;
        } else {
            if (errno == EINTR) continue;
            return -1;
        }
    }
    buf[i] = '\0';
    return (ssize_t)i;
}

// 移除字串結尾的換行符號，方便比對指令
static void trim_newline(char *s) {
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r')) {
        s[len - 1] = '\0';
        len--;
    }
}

// 動態增加目錄內容字串空間
static int append_text(char **buf, size_t *len, size_t *cap, const char *text) {
    size_t add = strlen(text);
    if (*len + add + 1 > *cap) {
        size_t newcap = (*cap == 0) ? 1024 : *cap;
        while (*len + add + 1 > newcap) newcap *= 2;

        char *tmp = (char *)realloc(*buf, newcap);
        if (tmp == NULL) return -1;

        *buf = tmp;
        *cap = newcap;
    }

    memcpy(*buf + *len, text, add);
    *len += add;
    (*buf)[*len] = '\0';
    return 0;
}

// 建立 server 端目前資料夾的目錄清單
static char *build_dir_listing(const char *path) {
    DIR *dir = opendir(path);
    if (dir == NULL) {
        char *msg = (char *)malloc(128);
        if (msg != NULL) {
            snprintf(msg, 128, "opendir error: %s\n", strerror(errno));
        }
        return msg;
    }

    char *listing = NULL;
    size_t len = 0, cap = 0;
    struct dirent *ent;
    int count = 0;

    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }

        if (append_text(&listing, &len, &cap, ent->d_name) < 0 ||
            append_text(&listing, &len, &cap, "\n") < 0) {
            free(listing);
            closedir(dir);
            return NULL;
        }

        count++;
    }

    closedir(dir);

    if (count == 0) {
        if (append_text(&listing, &len, &cap, "(empty)\n") < 0) {
            free(listing);
            return NULL;
        }
    }

    return listing;
}

// 只取檔案 basename，避免 client 用 ../ 或路徑影響 server 其他目錄
static const char *get_basename(const char *path) {
    const char *p1 = strrchr(path, '/');
    const char *p2 = strrchr(path, '\\');
    const char *p = p1;

    if (p2 != NULL && (p == NULL || p2 > p)) p = p2;

    return (p == NULL) ? path : p + 1;
}

// 處理 client 的 dir 指令，回傳 server 端目錄內容
static void handle_dir(int connfd) {
    char *listing = build_dir_listing(".");
    if (listing == NULL) {
        const char *err = "ERR cannot build directory listing\n";
        send_all(connfd, err, strlen(err));
        return;
    }

    char header[64];
    size_t len = strlen(listing);
    snprintf(header, sizeof(header), "OK %zu\n", len);

    send_all(connfd, header, strlen(header));
    send_all(connfd, listing, len);

    free(listing);
}

// 處理 client 的 put 指令，接收指定大小的檔案內容
static void handle_put(int connfd, char *cmdline) {
    char filename[MAXLINE];
    unsigned long long filesize;

    if (sscanf(cmdline, "PUT %1023s %llu", filename, &filesize) != 2) {
        const char *err = "ERR usage: put [filename]\n";
        send_all(connfd, err, strlen(err));
        return;
    }

    const char *base = get_basename(filename);

    if (base[0] == '\0' || strcmp(base, ".") == 0 || strcmp(base, "..") == 0) {
        const char *err = "ERR invalid filename\n";
        send_all(connfd, err, strlen(err));
        return;
    }

    FILE *fp = fopen(base, "wb");
    if (fp == NULL) {
        char err[MAXLINE];
        snprintf(err, sizeof(err), "ERR cannot create file: %s\n", strerror(errno));
        send_all(connfd, err, strlen(err));
        return;
    }

    const char *ready = "READY\n";
    if (send_all(connfd, ready, strlen(ready)) < 0) {
        fclose(fp);
        return;
    }

    char buf[FILEBUFSIZE];
    unsigned long long remain = filesize;

    while (remain > 0) {
        size_t want = (remain > FILEBUFSIZE) ? FILEBUFSIZE : (size_t)remain;
        ssize_t n = recv(connfd, buf, want, 0);

        if (n < 0) {
            if (errno == EINTR) continue;
            fclose(fp);
            return;
        }

        if (n == 0) {
            fclose(fp);
            return;
        }

        if (fwrite(buf, 1, (size_t)n, fp) != (size_t)n) {
            fclose(fp);
            const char *err = "ERR write file failed\n";
            send_all(connfd, err, strlen(err));
            return;
        }

        remain -= (unsigned long long)n;
    }

    fclose(fp);

    char ok[MAXLINE];
    snprintf(ok, sizeof(ok), "OK uploaded %s (%llu bytes)\n", base, filesize);
    send_all(connfd, ok, strlen(ok));
}

// 每個 client 連線由此函式處理，類似講義 str_echo，但改為指令處理
static void handle_client(int connfd) {
    char line[MAXLINE];

    while (1) {
        ssize_t n = read_line(connfd, line, sizeof(line));

        if (n == 0) break;
        if (n < 0) break;

        trim_newline(line);

        if (strcmp(line, "DIR") == 0) {
            handle_dir(connfd);
        } else if (strncmp(line, "PUT ", 4) == 0) {
            handle_put(connfd, line);
        } else if (strcmp(line, "EXIT") == 0) {
            const char *bye = "BYE\n";
            send_all(connfd, bye, strlen(bye));
            break;
        } else {
            const char *err = "ERR unknown command\n";
            send_all(connfd, err, strlen(err));
        }
    }
}

int main(int argc, char **argv) {
    int listenfd, connfd;
    pid_t childpid;
    socklen_t clilen;
    struct sockaddr_in cliaddr, servaddr;

    if (argc != 2) {
        fprintf(stderr, "usage: %s [server port]\n", argv[0]);
        exit(1);
    }

    int port = atoi(argv[1]);
    if (port <= 0 || port > 65535) {
        fprintf(stderr, "server port must be 1~65535\n");
        exit(1);
    }

    // 避免 child process 結束後產生 zombie process
    signal(SIGCHLD, SIG_IGN);

    listenfd = socket(AF_INET, SOCK_STREAM, 0);
    if (listenfd < 0) {
        perror("socket");
        exit(1);
    }

    // 讓 server 重啟時可以較快重新綁定同一個 port
    int opt = 1;
    setsockopt(listenfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    memset(&servaddr, 0, sizeof(servaddr));
    servaddr.sin_family = AF_INET;
    servaddr.sin_addr.s_addr = htonl(INADDR_ANY);
    servaddr.sin_port = htons((uint16_t)port);

    if (bind(listenfd, (SA *)&servaddr, sizeof(servaddr)) < 0) {
        perror("bind");
        close(listenfd);
        exit(1);
    }

    if (listen(listenfd, LISTENQ) < 0) {
        perror("listen");
        close(listenfd);
        exit(1);
    }

    printf("server started on port %d\n", port);

    for (;;) {
        clilen = sizeof(cliaddr);
        connfd = accept(listenfd, (SA *)&cliaddr, &clilen);

        if (connfd < 0) {
            if (errno == EINTR) continue;
            perror("accept");
            continue;
        }

        printf("client connected: %s:%d\n",
               inet_ntoa(cliaddr.sin_addr),
               ntohs(cliaddr.sin_port));

        // fork child process 處理 client，parent 繼續 accept 新連線。
        childpid = fork();

        if (childpid == 0) {
            close(listenfd);
            handle_client(connfd);
            close(connfd);
            exit(0);
        } else if (childpid > 0) {
            close(connfd);
        } else {
            perror("fork");
            close(connfd);
        }
    }
}