#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define MAXLINE 1024
#define FILEBUFSIZE 4096

typedef struct sockaddr SA;

// 確保 TCP 資料完整送出，因為 send 不一定一次送完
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

// 從 socket 讀取固定長度資料，用於接收 server 的目錄內容
static int recv_all(int fd, void *buf, size_t len) {
    char *p = (char *)buf;
    while (len > 0) {
        ssize_t n = recv(fd, p, len, 0);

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

// 從 socket 讀取一行回應，讀到 \n 為止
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

// 移除輸入或回應結尾的換行符號
static void trim_newline(char *s) {
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r')) {
        s[len - 1] = '\0';
        len--;
    }
}

// 只取檔案 basename，讓上傳到 server 的檔名不包含本地路徑
static const char *get_basename(const char *path) {
    const char *p1 = strrchr(path, '/');
    const char *p2 = strrchr(path, '\\');
    const char *p = p1;

    if (p2 != NULL && (p == NULL || p2 > p)) p = p2;

    return (p == NULL) ? path : p + 1;
}

// 處理 ldir，列出 client 端目前資料夾內容
static void do_ldir(void) {
    DIR *dir = opendir(".");

    if (dir == NULL) {
        printf("opendir error: %s\n", strerror(errno));
        return;
    }

    struct dirent *ent;
    int count = 0;

    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }

        printf("%s\n", ent->d_name);
        count++;
    }

    if (count == 0) {
        printf("(empty)\n");
    }

    closedir(dir);
}

// 處理 dir，向 server 要求 server 端目錄內容
static void do_dir(int sockfd) {
    const char *cmd = "DIR\n";
    char header[MAXLINE];

    if (send_all(sockfd, cmd, strlen(cmd)) < 0) {
        printf("send DIR failed\n");
        return;
    }

    if (read_line(sockfd, header, sizeof(header)) <= 0) {
        printf("server closed connection\n");
        return;
    }

    trim_newline(header);

    if (strncmp(header, "OK ", 3) != 0) {
        printf("%s\n", header);
        return;
    }

    size_t len = 0;
    if (sscanf(header + 3, "%zu", &len) != 1) {
        printf("invalid server response\n");
        return;
    }

    char buf[FILEBUFSIZE + 1];
    size_t remain = len;

    while (remain > 0) {
        size_t want = (remain > FILEBUFSIZE) ? FILEBUFSIZE : remain;

        if (recv_all(sockfd, buf, want) < 0) {
            printf("receive directory listing failed\n");
            return;
        }

        buf[want] = '\0';
        printf("%s", buf);
        remain -= want;
    }
}

// 處理 put，讀取 client 本地檔案並傳送到 server
static void do_put(int sockfd, const char *filename) {
    if (filename == NULL || filename[0] == '\0') {
        printf("usage: put [filename]\n");
        return;
    }

    struct stat st;

    if (stat(filename, &st) < 0) {
        printf("cannot stat file: %s\n", strerror(errno));
        return;
    }

    if (!S_ISREG(st.st_mode)) {
        printf("not a regular file\n");
        return;
    }

    FILE *fp = fopen(filename, "rb");
    if (fp == NULL) {
        printf("cannot open file: %s\n", strerror(errno));
        return;
    }

    const char *base = get_basename(filename);

    char cmd[MAXLINE];
    snprintf(cmd, sizeof(cmd), "PUT %s %lld\n", base, (long long)st.st_size);

    if (send_all(sockfd, cmd, strlen(cmd)) < 0) {
        printf("send PUT command failed\n");
        fclose(fp);
        return;
    }

    char response[MAXLINE];

    if (read_line(sockfd, response, sizeof(response)) <= 0) {
        printf("server closed connection\n");
        fclose(fp);
        return;
    }

    trim_newline(response);

    if (strcmp(response, "READY") != 0) {
        printf("%s\n", response);
        fclose(fp);
        return;
    }

    char buf[FILEBUFSIZE];
    size_t nread;

    while ((nread = fread(buf, 1, sizeof(buf), fp)) > 0) {
        if (send_all(sockfd, buf, nread) < 0) {
            printf("send file data failed\n");
            fclose(fp);
            return;
        }
    }

    fclose(fp);

    if (read_line(sockfd, response, sizeof(response)) <= 0) {
        printf("server closed connection after upload\n");
        return;
    }

    trim_newline(response);
    printf("%s\n", response);
}

int main(int argc, char **argv) {
    int sockfd;
    struct sockaddr_in servaddr;
    char line[MAXLINE];

    if (argc != 3) {
        fprintf(stderr, "usage: %s [server IP address] [server port]\n", argv[0]);
        exit(1);
    }

    int port = atoi(argv[2]);
    if (port <= 0 || port > 65535) {
        fprintf(stderr, "server port must be 1~65535\n");
        exit(1);
    }

    sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sockfd < 0) {
        perror("socket");
        exit(1);
    }

    memset(&servaddr, 0, sizeof(servaddr));
    servaddr.sin_family = AF_INET;
    servaddr.sin_port = htons((uint16_t)port);

    if (inet_pton(AF_INET, argv[1], &servaddr.sin_addr) <= 0) {
        fprintf(stderr, "inet_pton error for %s\n", argv[1]);
        close(sockfd);
        exit(1);
    }

    if (connect(sockfd, (SA *)&servaddr, sizeof(servaddr)) < 0) {
        perror("connect");
        close(sockfd);
        exit(1);
    }

    printf("connected to %s:%d\n", argv[1], port);
    printf("commands: ldir | dir | put [filename] | exit\n");

    while (1) {
        printf("tcpcli01> ");
        fflush(stdout);

        if (fgets(line, sizeof(line), stdin) == NULL) {
            break;
        }

        trim_newline(line);

        if (strlen(line) == 0) {
            continue;
        }

        if (strcmp(line, "ldir") == 0) {
            do_ldir();
        } else if (strcmp(line, "dir") == 0) {
            do_dir(sockfd);
        } else if (strncmp(line, "put ", 4) == 0) {
            char filename[MAXLINE];

            if (sscanf(line + 4, "%1023s", filename) != 1) {
                printf("usage: put [filename]\n");
            } else {
                do_put(sockfd, filename);
            }
        } else if (strcmp(line, "exit") == 0) {
            const char *cmd = "EXIT\n";
            char response[MAXLINE];

            send_all(sockfd, cmd, strlen(cmd));

            if (read_line(sockfd, response, sizeof(response)) > 0) {
                trim_newline(response);
                printf("%s\n", response);
            }

            break;
        } else {
            printf("unknown command. commands: ldir | dir | put [filename] | exit\n");
        }
    }

    close(sockfd);
    return 0;
}