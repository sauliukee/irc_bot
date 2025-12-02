#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <semaphore.h>
#include <time.h>
#include <stdbool.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <curl/curl.h>
#include <jansson.h>

#define SERVER "10.1.0.46"
#define PORT 6667
#define BUFFER_SIZE 1024
#define MAX_CHANNELS 256
#define MAX_RESPONSES 64
#define SHM_NAME "/chatbot_shm"
#define SEM_NAME "/chatbot_sem"
#define LOG_SIZE 4096
#define AUTH_STATE_SIZE (MAX_CHANNELS * sizeof(bool))
#define ALIVE_TIMEOUT 300
#define MAX_IGNORED_USERS 32
#define IGNORED_USERS_SIZE (MAX_IGNORED_USERS * 32)
#define SHM_SIZE (LOG_SIZE + AUTH_STATE_SIZE + IGNORED_USERS_SIZE)


char *bot_name = "MIFBot";
char *real_name = "MIF IRC Bot";
char *shm_ptr = NULL;
sem_t *sem = NULL;
char authenticated_users[MAX_CHANNELS][32];
int pipe_fd[2];
int topic_pipe_fd[2];
int notify_pipe_fd[2];
int alive_pipe_fd[MAX_CHANNELS][2]; 
char admin_pass[64] = {0};
char channels[MAX_CHANNELS][32];
int channel_count = 0;
pid_t bot_pids[MAX_CHANNELS];
time_t last_alive[MAX_CHANNELS];
char (*ignored_users)[32]; 
int *ignored_count_ptr;   


typedef struct {
    char key[256];
    char value[1024];
} Narrative;

Narrative responses[MAX_RESPONSES];
int response_count = 0;

struct MemoryStruct {
    char *memory;
    size_t size;
};

static size_t WriteMemoryCallback(void *contents, size_t size, size_t nmemb, void *userp) {
    size_t realsize = size * nmemb;
    struct MemoryStruct *mem = (struct MemoryStruct*)userp;

    mem->memory = (char*)realloc(mem->memory, mem->size + realsize + 1);
    if (mem->memory == NULL) {
        fprintf(stderr, "[ERROR] Not enough memory (realloc returned NULL)\n");
        return 0;
    }

    memcpy(&mem->memory[mem->size], contents, realsize);
    mem->size += realsize;
    mem->memory[mem->size] = '\0';

    return realsize;
}

static char* read_api_key() {
    static char api_key[256];
    FILE *fp = fopen("apikey.txt", "r");
    if (!fp) {
        fprintf(stderr, "[ERROR] Failed to open apikey.txt\n");
        return NULL;
    }
    if (fgets(api_key, sizeof(api_key), fp) == NULL) {
        fprintf(stderr, "[ERROR] Failed to read API key\n");
        fclose(fp);
        return NULL;
    }
    fclose(fp);

    size_t len = strlen(api_key);
    while (len > 0 && (api_key[len - 1] == '\n' || api_key[len - 1] == '\r' || api_key[len - 1] == ' ' || api_key[len - 1] == '\t')) {
        api_key[len - 1] = '\0';
        len--;
    }

    if (len == 0) {
        fprintf(stderr, "[ERROR] API key is empty\n");
        return NULL;
    }
    return api_key;
}

void handle_sigchld(int sig) {
    (void)sig;
    while (waitpid(-1, NULL, WNOHANG) > 0);
}

void handle_sigterm(int sig) {
    (void)sig;
    fprintf(stderr, "[SIGTERM] Bot %d shutting down\n", getpid());
    munmap(shm_ptr, SHM_SIZE);
    sem_close(sem);
    shm_unlink(SHM_NAME);
    sem_unlink(SEM_NAME);
    curl_global_cleanup();
    exit(0);
}

void send_irc(int sockfd, const char *msg) {
    char safe_msg[512]; 

    size_t len = strlen(msg);
    if (len > 510) {
        len = 510;
    }

    memcpy(safe_msg, msg, len);
    safe_msg[len] = '\r';
    safe_msg[len + 1] = '\n';
    safe_msg[len + 2] = '\0';

    ssize_t sent = send(sockfd, safe_msg, len + 2, 0);
    if (sent < 0) {
        perror("[ERROR] send failed");
    } else {
        fprintf(stderr, ">> %.*s", (int)(len + 2), safe_msg);
    }
}

bool is_ignored(const char *user) {
    for (int i = 0; i < *ignored_count_ptr; i++) {
        if (strcasecmp(ignored_users[i], user) == 0) {
            return true;
        }
    }
    return false;
}

void add_ignored(const char *user) {
    sem_wait(sem);
    if (*ignored_count_ptr < MAX_IGNORED_USERS) {
        snprintf(ignored_users[*ignored_count_ptr], 32, "%s", user);
        (*ignored_count_ptr)++;
    }
    sem_post(sem);
}

void remove_ignored(const char *user) {
    sem_wait(sem);
    for (int i = 0; i < *ignored_count_ptr; i++) {
        if (strcasecmp(ignored_users[i], user) == 0) {
            for (int j = i; j < *ignored_count_ptr - 1; j++) {
                memmove(ignored_users[j], ignored_users[j + 1], 32);
            }
            (*ignored_count_ptr)--;
            break;
        }
    }
    sem_post(sem);
}



void append_log(const char *entry) {
    if (!shm_ptr || !sem) return;
    sem_wait(sem);
    time_t now = time(NULL);
    char timestamp[32];
    strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", localtime(&now));
    char logentry[512];
    snprintf(logentry, sizeof(logentry), "[%s] %s", timestamp, entry);
    strncat(shm_ptr, logentry, LOG_SIZE - strlen(shm_ptr) - 1);
    sem_post(sem);
}

void load_narratives(const char *filename, int sockfd, const char *channel) {
    FILE *fp = fopen(filename, "r");
    if (!fp) {
        fprintf(stderr, "[ERROR] Failed to open file: %s\n", filename);
        if (sockfd >= 0 && strcasecmp(channel, "#admin") == 0) {
            char msg[BUFFER_SIZE];
            snprintf(msg, sizeof(msg), "PRIVMSG #admin :Failed to load narratives: %s\r\n", filename);
            send_irc(sockfd, msg);
        }
        return;
    }

    response_count = 0;
    char line[255];
    while (fgets(line, sizeof(line), fp)) {
        line[strcspn(line, "\n")] = '\0';
        if (strlen(line) == 0) continue;
        char *eq = strchr(line, '=');
        if (eq && response_count < MAX_RESPONSES) {
            *eq = '\0';
            if (strlen(line) < sizeof(responses[response_count].key)) {
                snprintf(responses[response_count].key, sizeof(responses[response_count].key), "%s", line);
            } else {
                fprintf(stderr, "[WARNING] Key too long in %s, skipping: %s\n", filename, line);
                continue;
            }
            if (strlen(eq + 1) < sizeof(responses[response_count].value)) {
                snprintf(responses[response_count].value, sizeof(responses[response_count].value), "%s", eq + 1);
            } else {
                fprintf(stderr, "[WARNING] Value too long in %s, skipping: %s\n", filename, eq + 1);
                continue;
            }
            response_count++;
        }
    }
    fclose(fp);
    fprintf(stderr, "[DEBUG] Loaded %d narratives from %s\n", response_count, filename);
    if (response_count == 0 && sockfd >= 0 && strcasecmp(channel, "#admin") == 0) {
        char msg[BUFFER_SIZE];
        snprintf(msg, sizeof(msg), "PRIVMSG #admin :Failed to load narratives: %s (empty or invalid file)\r\n", filename);
        send_irc(sockfd, msg);
    }
}

const char* extract_message_text(const char *irc_line) {
    const char *msg_start = strstr(irc_line, "PRIVMSG");
    if (msg_start) {
        msg_start = strchr(msg_start, ':');
        if (msg_start) return msg_start + 1;
    }
    return NULL;
}

const char* get_response_from_text(const char *irc_line) {
    static char clean[BUFFER_SIZE];
    snprintf(clean, sizeof(clean), "%s", irc_line);
    clean[strcspn(clean, "\r\n")] = '\0';

    if (strlen(clean) == 0) {
        fprintf(stderr, "[DEBUG] Empty message, no response found.\n");
        return NULL;
    }

    char temp[BUFFER_SIZE];
    int j = 0;
    for (size_t i = 0; clean[i]; i++) {
        if (isalnum(clean[i]) || clean[i] == ' ' || clean[i] == '/' || clean[i] == '?') {
            temp[j++] = tolower(clean[i]);
        }
    }
    temp[j] = '\0';

    fprintf(stderr, "[DEBUG] Analyzing message: \"%s\"\n", temp);

    for (int i = 0; i < response_count; i++) {
        char key[256];
        snprintf(key, sizeof(key), "%s", responses[i].key);
        for (char *k = key; *k; k++) {
            *k = tolower(*k);
        }

        if (strstr(temp, key)) {
            fprintf(stderr, "[DEBUG] Found response: %s\n", responses[i].value);
            return responses[i].value;
        }
    }

    fprintf(stderr, "[DEBUG] No response found in narratives.\n");
    return NULL;
}

char* query_openai(const char* prompt, const char* channel, int sockfd) {
    static char answer[4096] = {0};

    char* api_key = read_api_key();
    if (!api_key) {
        fprintf(stderr, "[ERROR] Failed to load OpenAI API key\n");
        char msg[BUFFER_SIZE];
        snprintf(msg, sizeof(msg), "PRIVMSG %s :[ERROR] Failed to load OpenAI API key.\r\n", channel);
        send_irc(sockfd, msg);
        return NULL;
    }

    CURL *curl = curl_easy_init();
    if (!curl) {
        fprintf(stderr, "[ERROR] Failed to initialize curl\n");
        char msg[BUFFER_SIZE];
        snprintf(msg, sizeof(msg), "PRIVMSG %s :[ERROR] Failed to initialize curl.\r\n", channel);
        send_irc(sockfd, msg);
        return NULL;
    }

    struct MemoryStruct chunk;
    chunk.memory = (char*)malloc(1);
    chunk.size = 0;

    if (!chunk.memory) {
        fprintf(stderr, "[ERROR] Malloc failed\n");
        curl_easy_cleanup(curl);
        char msg[BUFFER_SIZE];
        snprintf(msg, sizeof(msg), "PRIVMSG %s :[ERROR] Failed to allocate memory.\r\n", channel);
        send_irc(sockfd, msg);
        return NULL;
    }

    char role[64];
    const char* context = "general IRC topics";
    if (strcasecmp(channel, "#unix") == 0) {
        snprintf(role, sizeof(role), "Unix bot");
        context = "Unix topics";
    } else if (strcasecmp(channel, "#linux") == 0) {
        snprintf(role, sizeof(role), "Linux bot");
        context = "Linux topics";
    } else if (strcasecmp(channel, "#space") == 0) {
        snprintf(role, sizeof(role), "Space bot");
        context = "space exploration";
    } else {
        snprintf(role, sizeof(role), "IRC bot");
    }

    char clean_prompt[256];
    int j = 0;
    for (size_t i = 0; prompt[i] && j < (int)sizeof(clean_prompt) - 1; i++) {
        if (prompt[i] != '\r' && prompt[i] != '\n') {
            clean_prompt[j++] = prompt[i];
        }
    }
    clean_prompt[j] = '\0';

    char full_prompt[512];
    snprintf(full_prompt, sizeof(full_prompt),
        "You are a %s. Respond to %s in the context of %s.", role, clean_prompt, context);

    char json_data[2048];
    snprintf(json_data, sizeof(json_data),
        "{\"model\":\"gpt-3.5-turbo\",\"messages\":[{\"role\":\"user\",\"content\":\"%s\"}],\"temperature\":0.7}",
        full_prompt);

    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, "Content-Type: application/json");
    char auth_header[512];
    snprintf(auth_header, sizeof(auth_header), "Authorization: Bearer %s", api_key);
    headers = curl_slist_append(headers, auth_header);

    curl_easy_setopt(curl, CURLOPT_URL, "https://api.openai.com/v1/chat/completions");
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, json_data);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteMemoryCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, (void*)&chunk);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);

    CURLcode res = curl_easy_perform(curl);

    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    if (res != CURLE_OK) {
        fprintf(stderr, "[ERROR] Curl operation failed: %s\n", curl_easy_strerror(res));
        char msg[BUFFER_SIZE];
        snprintf(msg, sizeof(msg), "PRIVMSG %s :[ERROR] OpenAI server error: %s\r\n", channel, curl_easy_strerror(res));
        send_irc(sockfd, msg);
    } else if (http_code != 200) {
        fprintf(stderr, "[ERROR] HTTP response code: %ld\n", http_code);
        char msg[BUFFER_SIZE];
        snprintf(msg, sizeof(msg), "PRIVMSG %s :[ERROR] OpenAI HTTP code: %ld\r\n", channel, http_code);
        send_irc(sockfd, msg);
    } else {
        json_error_t error;
        json_t *root = json_loads(chunk.memory, 0, &error);
        if (!root) {
            fprintf(stderr, "[ERROR] JSON parsing error: %s\n", error.text);
            char msg[BUFFER_SIZE];
            snprintf(msg, sizeof(msg), "PRIVMSG %s :[ERROR] JSON parsing error: %s\r\n", channel, error.text);
            send_irc(sockfd, msg);
        } else {
            json_t *choices = json_object_get(root, "choices");
            if (json_is_array(choices) && json_array_size(choices) > 0) {
                json_t *choice = json_array_get(choices, 0);
                json_t *message = json_object_get(choice, "message");
                if (json_is_object(message)) {
                    json_t *content = json_object_get(message, "content");
                    if (json_is_string(content)) {
                        const char *text = json_string_value(content);
                        if (text) {
                            snprintf(answer, sizeof(answer), "%s", text);
                            for (char *p = answer; *p; p++) {
                                if (*p == '\n') *p = ' ';
                            }
                        }
                    }
                }
            }
            json_decref(root);
        }
    }

    curl_easy_cleanup(curl);
    curl_slist_free_all(headers);
    free(chunk.memory);

    if (answer[0] == '\0') {
        char msg[BUFFER_SIZE];
        snprintf(msg, sizeof(msg), "PRIVMSG %s :[ERROR] Failed to retrieve response.\r\n", channel);
        send_irc(sockfd, msg);
        return NULL;
    }
    return answer;
}


int read_channels(char channels[MAX_CHANNELS][32]) {
    FILE *fp = fopen("config.txt", "r");
    if (!fp) {
        fprintf(stderr, "[ERROR] config.txt\n");
        exit(1);
    }
    char line[256];
    int count = 0;
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "channels=", 9) == 0) {
            char *token = strtok(line + 9, ",\n ");
            while (token && count < MAX_CHANNELS) {
                snprintf(channels[count], sizeof(channels[count]), "%s", token);
                count++;
                token = strtok(NULL, ",\n ");
            }
        } else if (strncmp(line, "admin=", 6) == 0) {
            char *userpass = line + 6;
            char *sep = strchr(userpass, ':');
            if (sep) {
                sep++;
                sep[strcspn(sep, "\r\n")] = '\0';
                snprintf(admin_pass, sizeof(admin_pass), "%s", sep);
                fprintf(stderr, "[DEBUG] Loaded admin password from config.txt\n");
            }
        }
    }
    fclose(fp);
    channel_count = count;
    fprintf(stderr, "[DEBUG] Read %d channels from config.txt\n", count);
    return count;
}

void run_bot(const char *channel, int channel_index, int alive_read_fd) {
    fprintf(stderr, "[DEBUG] Starting bot for channel: %s (index: %d)\n", channel, channel_index);
    bool *is_authenticated = (bool*)(shm_ptr + LOG_SIZE + channel_index * sizeof(bool));
    char narrative_file[128];

    if (strcasecmp(channel, "#unix") == 0) {
        snprintf(narrative_file, sizeof(narrative_file), "narratives/unix.txt");
    } else if (strcasecmp(channel, "#linux") == 0) {
        snprintf(narrative_file, sizeof(narrative_file), "narratives/linux.txt");
    } else if (strcasecmp(channel, "#space") == 0) {
        snprintf(narrative_file, sizeof(narrative_file), "narratives/space.txt");
    } else if (strcasecmp(channel, "#admin") == 0) {
        snprintf(narrative_file, sizeof(narrative_file), "narratives/admin.txt");
    } else {
        snprintf(narrative_file, sizeof(narrative_file), "narratives/unix.txt");
    }
    load_narratives(narrative_file, -1, channel);

    int sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sockfd < 0) {
        fprintf(stderr, "[ERROR] socket: %s\n", channel);
        exit(1);
    }

    struct sockaddr_in serv_addr = {0};
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_port = htons(PORT);
    if (inet_pton(AF_INET, SERVER, &serv_addr.sin_addr) <= 0) {
        fprintf(stderr, "[ERROR] Invalid address: %s\n", channel);
        exit(1);
    }

    char dynamic_nick[10];
    if (strcasecmp(channel, "#admin") == 0) {
        snprintf(dynamic_nick, sizeof(dynamic_nick), "bsaei8778");
    } else {
        snprintf(dynamic_nick, sizeof(dynamic_nick), "bsaei87%c", tolower(channel[1]));
    }

    while (connect(sockfd, (struct sockaddr*)&serv_addr, sizeof(serv_addr)) < 0) {
        fprintf(stderr, "[ERROR] connect failed: %s, retrying in 5 seconds...\n", channel);
        close(sockfd);
        sleep(5);
        sockfd = socket(AF_INET, SOCK_STREAM, 0);
    }

    char msg[BUFFER_SIZE];
    snprintf(msg, sizeof(msg), "NICK %s\r\n", dynamic_nick);
    send_irc(sockfd, msg);
    snprintf(msg, sizeof(msg), "USER bsaei8778 0 * :%s\r\n", real_name);
    send_irc(sockfd, msg);

    fd_set readfds;
    struct timeval tv;
    FD_ZERO(&readfds);
    FD_SET(sockfd, &readfds);
    tv.tv_sec = 2;
    tv.tv_usec = 0;
    bool registered = false;

    while (!registered) {
        int sel = select(sockfd + 1, &readfds, NULL, NULL, &tv);
        if (sel < 0) {
            fprintf(stderr, "[ERROR] select during registration: %s\n", channel);
            close(sockfd);
            exit(1);
        }
        if (sel > 0 && FD_ISSET(sockfd, &readfds)) {
            char buf[BUFFER_SIZE] = {0};
            int n = recv(sockfd, buf, sizeof(buf) - 1, 0);
            if (n <= 0) {
                fprintf(stderr, "[ERROR] recv failed: %s\n", channel);
                close(sockfd);
                exit(1);
            }
            buf[n] = '\0';
            fprintf(stderr, "<< %s", buf);
            if (strstr(buf, "001") || strstr(buf, "433")) {
                registered = true;
            }
        }
        tv.tv_sec = 1;
    }

    snprintf(msg, sizeof(msg), "JOIN %s\r\n", channel);
    send_irc(sockfd, msg);

    while (true) {
        FD_ZERO(&readfds);
        FD_SET(sockfd, &readfds);
        FD_SET(topic_pipe_fd[0], &readfds);
        FD_SET(notify_pipe_fd[0], &readfds);
        FD_SET(alive_read_fd, &readfds);

        int maxfd = sockfd;
        if (topic_pipe_fd[0] > maxfd) maxfd = topic_pipe_fd[0];
        if (notify_pipe_fd[0] > maxfd) maxfd = notify_pipe_fd[0];
        if (alive_read_fd > maxfd) maxfd = alive_read_fd;

        int sel = select(maxfd + 1, &readfds, NULL, NULL, NULL);
        if (sel < 0) {
            fprintf(stderr, "[ERROR] select loop: %s\n", channel);
            close(sockfd);
            exit(1);
        }

        if (FD_ISSET(alive_read_fd, &readfds)) {
            char alive_buf[64];
            int n = read(alive_read_fd, alive_buf, sizeof(alive_buf) - 1);
            if (n > 0) {
                alive_buf[n] = '\0';
                alive_buf[strcspn(alive_buf, "\r\n")] = '\0';

                fprintf(stderr, "[DEBUG] Got alive ping: '%s' (current channel: '%s')\n", alive_buf, channel);

                if (strcasecmp(alive_buf, channel) == 0) {
                    time_t now = time(NULL);
                    struct tm *t = localtime(&now);
                    char timestamp[32];
                    strftime(timestamp, sizeof(timestamp), "%H:%M", t);
                    snprintf(msg, sizeof(msg), "PRIVMSG %s :[%s] I'm alive!\r\n", channel, channel);
                    send_irc(sockfd, msg);
                    char logentry[2048];
                    snprintf(logentry, sizeof(logentry), "[%s] [%s] I'm alive!\n", channel, timestamp);
                    append_log(logentry);
                    last_alive[channel_index] = now;
                }
            }
        }

        if (FD_ISSET(notify_pipe_fd[0], &readfds)) {
            char notify_buf[128];
            int bytes_read = read(notify_pipe_fd[0], notify_buf, sizeof(notify_buf) - 1);
            if (bytes_read > 0) {
                notify_buf[bytes_read] = '\0';
                notify_buf[strcspn(notify_buf, "\n")] = '\0';
                char *mentioned_channel = strtok(notify_buf, ":");
                char *from_channel = strtok(NULL, "\n");
                if (mentioned_channel && from_channel) {
                    if (strcasecmp(mentioned_channel, channel) == 0) {
                        snprintf(msg, sizeof(msg), "PRIVMSG %s :Someone mentioned %s in %s!\r\n", channel, channel, from_channel);
                        send_irc(sockfd, msg);
                        char logentry[1024];
                        snprintf(logentry, sizeof(logentry), "[%s] Someone mentioned %s in %s\n", channel, channel, from_channel);
                        append_log(logentry);
                        snprintf(narrative_file, sizeof(narrative_file), "narratives/%s.txt", mentioned_channel + 1);
                        load_narratives(narrative_file, sockfd, channel);
                    }
                }
            }
        }

        if (FD_ISSET(topic_pipe_fd[0], &readfds)) {
            char topic_buf[64];
            int n = read(topic_pipe_fd[0], topic_buf, sizeof(topic_buf) - 1);
            if (n > 0) {
                topic_buf[n] = '\0';
                topic_buf[strcspn(topic_buf, "\n")] = '\0';
                snprintf(narrative_file, sizeof(narrative_file), "narratives/%s.txt", topic_buf);
                load_narratives(narrative_file, sockfd, topic_buf);
                fprintf(stderr, "[TOPIC] New file: %s\n", narrative_file);
                char logentry[1024];
                snprintf(logentry, sizeof(logentry), "[%s] Topic changed: %s\n", channel, topic_buf);
                append_log(logentry);
            }
        }

        if (FD_ISSET(sockfd, &readfds)) {
            char buf[BUFFER_SIZE] = {0};
            int n = recv(sockfd, buf, sizeof(buf) - 1, 0);
            if (n <= 0) {
                fprintf(stderr, "[ERROR] Connection lost: %s, reconnecting in 5 seconds...\n", channel);
                close(sockfd);
                exit(1);
            }

            buf[n] = '\0';
            fprintf(stderr, "<< %s", buf);

            if (strncmp(buf, "PING", 4) == 0) {
                char *ping_msg = strstr(buf, "PING :");
                if (ping_msg) {
                    ping_msg += 6;
                    snprintf(msg, sizeof(msg), "PONG :%s\r\n", ping_msg);
                    send_irc(sockfd, msg);
                }
                continue;
            }

            char *chan_start = strstr(buf, "PRIVMSG");
            if (chan_start) {
                char target[32];
                char sender[32] = {0};
                if (sscanf(buf, ":%31[^!@ ]!%*[^ ] PRIVMSG %31s :", sender, target) != 2) {
                    fprintf(stderr, "[ERROR] Failed to parse PRIVMSG: %s\n", buf);
                    continue;
                }

                bool is_channel_msg = (target[0] == '#');
                bool is_private_msg = (strcasecmp(target, dynamic_nick) == 0);

                fprintf(stderr, "[DEBUG] Target: %s, Sender: %s, Channel: %s, is_channel_msg: %d, is_private_msg: %d\n",
                        target, sender, channel, is_channel_msg, is_private_msg);

                bool is_bot = false;
                if (sender[0] == 'b') {
                    int len = strlen(sender);
                    if (len == 8) {
                        is_bot = true;
                        for (int i = 1; i < 8; i++) {
                            if (!isdigit(sender[i])) {
                                is_bot = false;
                                break;
                            }
                        }
                    } else if (len == 9) {
                        is_bot = true;
                        for (int i = 1; i < 5; i++) {
                            if (!isalpha(sender[i])) {
                                is_bot = false;
                                break;
                            }
                        }
                        for (int i = 5; i < 9; i++) {
                            if (!isdigit(sender[i])) {
                                is_bot = false;
                                break;
                            }
                        }
                    }
                }
		if (is_bot || strcasecmp(sender, dynamic_nick) == 0 || is_ignored(sender)) {
                    fprintf(stderr, "[DEBUG] Ignoring: %s (is_bot/self/ignored)\n", sender);
                    continue;
                }

                const char *msg_text = extract_message_text(buf);
                if (!msg_text) continue;

                char clean_msg[BUFFER_SIZE];
                snprintf(clean_msg, sizeof(clean_msg), "%s", msg_text);
                clean_msg[strcspn(clean_msg, "\r\n")] = '\0';
                fprintf(stderr, "[DEBUG] [%s] Received message: %s\n", channel, clean_msg);

                if ((is_channel_msg && strcasecmp(target, "#admin") == 0) || is_private_msg) {
                    fprintf(stderr, "[DEBUG] Checking admin area: target=%s, msg='%s'\n", target, clean_msg);
                    if (strncmp(clean_msg, "/login", 6) == 0 || strncmp(clean_msg, "!login", 6) == 0 || strncmp(clean_msg, "login", 5) == 0) {
                        char *pass = clean_msg + 6;
                        while (*pass == ' ') pass++;

                        if (*pass == '\0') {
                            snprintf(msg, sizeof(msg), "PRIVMSG %s :No password provided!\r\n", is_private_msg ? sender : "#admin");
                            send_irc(sockfd, msg);
                            continue;
                        }

                        pass[strcspn(pass, "\r\n")] = '\0';
                        fprintf(stderr, "[DEBUG] Attempted password: %s\n", pass);
                        if (strcmp(pass, admin_pass) == 0) {
                            *is_authenticated = true;
                            snprintf(authenticated_users[channel_index], sizeof(authenticated_users[channel_index]), "%s", sender);
                            snprintf(msg, sizeof(msg), "PRIVMSG %s :Admin authenticated successfully!\r\n", is_private_msg ? sender : "#admin");
                            send_irc(sockfd, msg);
                            char logentry[1024];
                            snprintf(logentry, sizeof(logentry), "[%s] Admin authenticated: %s\n", channel, sender);
                            append_log(logentry);
                        } else {
                            snprintf(msg, sizeof(msg), "PRIVMSG %s :Incorrect password!\r\n", is_private_msg ? sender : "#admin");
                            send_irc(sockfd, msg);
                            char logentry[1024];
                            snprintf(logentry, sizeof(logentry), "[%s] Incorrect password: %.200s\n", channel, pass);
                            append_log(logentry);
                        }

                        continue;
                    } else if (*is_authenticated && strcmp(sender, authenticated_users[channel_index]) == 0) {
                        fprintf(stderr, "[DEBUG] Authenticated user %s, command: %s\n", sender, clean_msg);

                        if (strncmp(clean_msg, "/stop", 5) == 0 || strncmp(clean_msg, "!stop", 5) == 0 || strncmp(clean_msg, "stop", 4) == 0) {
                            snprintf(msg, sizeof(msg), "PRIVMSG %s :Bot shutting down!\r\n", is_private_msg ? sender : "#admin");
                            send_irc(sockfd, msg);
                            char logentry[1024];
                            snprintf(logentry, sizeof(logentry), "[%s] Bot shutting down\n", channel);
                            append_log(logentry);
                            close(sockfd);
                            exit(0);
                        } else if (strncmp(clean_msg, "/ignore", 7) == 0 || strncmp(clean_msg, "!ignore", 7) == 0 || strncmp(clean_msg, "ignore", 6) == 0) {
                            char *nick_start = clean_msg + 7;
                            while (*nick_start == ' ') nick_start++;
                            if (*nick_start) {
                                add_ignored(nick_start);
                                snprintf(msg, sizeof(msg), "PRIVMSG %s :Ignoring user: %.31s\r\n", channel, nick_start);
                                send_irc(sockfd, msg);
                                char logentry[1024];
                                snprintf(logentry, sizeof(logentry), "[%s] Ignoring user: %.31s\n", channel, nick_start);
                                append_log(logentry);
                            }
                        } else if (strncmp(clean_msg, "/unignore", 9) == 0 || strncmp(clean_msg, "!unignore", 9) == 0 || strncmp(clean_msg, "unignore", 8) == 0) {
                            char *nick_start = clean_msg + 9;
                            while (*nick_start == ' ') nick_start++;
                            if (*nick_start) {
                                remove_ignored(nick_start);
                                snprintf(msg, sizeof(msg), "PRIVMSG %s :Stopped ignoring user: %.31s\r\n", channel, nick_start);
                                send_irc(sockfd, msg);
                                char logentry[1024];
                                snprintf(logentry, sizeof(logentry), "[%s] Stopped ignoring user: %.31s\n", channel, nick_start);
                                append_log(logentry);
                            }
                       
                        
                        } else if (strncmp(clean_msg, "/topic", 6) == 0 || strncmp(clean_msg, "!topic", 6) == 0 || strncmp(clean_msg, "topic", 5) == 0) {
                            char *topic_start = clean_msg + 6;
                            while (*topic_start == ' ') topic_start++;
                            char topic[64];
                            strncpy(topic, topic_start, sizeof(topic) - 1);
                            topic[sizeof(topic) - 1] = '\0';

                            dprintf(topic_pipe_fd[1], "%s\n", topic);
                            snprintf(msg, sizeof(msg), "PRIVMSG %s :Topic changed: %s\r\n", channel, topic);
                            send_irc(sockfd, msg);
                            char logentry[1024];
                            snprintf(logentry, sizeof(logentry), "[%s] Topic changed: %s\n", channel, topic);
                            append_log(logentry);
                        } else {
                            const char *resp = get_response_from_text(clean_msg);
                            if (resp) {
                                snprintf(msg, sizeof(msg), "PRIVMSG %s :%s\r\n", channel, resp);
                                send_irc(sockfd, msg);
                            }
                        }
                        continue;
                    } else {
                        fprintf(stderr, "[DEBUG] Unauthenticated user, checking narratives: '%s'\n", clean_msg);
                        const char *resp = get_response_from_text(clean_msg);
                        if (resp) {
                            snprintf(msg, sizeof(msg), "PRIVMSG %s :%s\r\n", channel, resp);
                            send_irc(sockfd, msg);
                        }
                        continue;
                    }
                }

                if (is_channel_msg && strcasecmp(target, channel) == 0) {
                    char *mention = strchr(clean_msg, '#');
                    if (mention) {
                        char mentioned_channel[32];
                        sscanf(mention, "%31[^ \r\n]", mentioned_channel);
                        mentioned_channel[strcspn(mentioned_channel, "\r\n")] = '\0';
                        bool valid_channel = false;
                        for (int i = 0; i < channel_count; i++) {
                            if (strcasecmp(mentioned_channel, channels[i]) == 0) {
                                valid_channel = true;
                                break;
                            }
                        }
                        if (valid_channel && strcasecmp(mentioned_channel, channel) != 0) {
                            char notify_msg[256];
                            snprintf(notify_msg, sizeof(notify_msg), "%s:%s\n", mentioned_channel, channel);
                            write(notify_pipe_fd[1], notify_msg, strlen(notify_msg));
                            fprintf(stderr, "[CROSS-CHANNEL] Mentioned %s in %s\n", mentioned_channel, channel);
                            char logentry[1024];
                            snprintf(logentry, sizeof(logentry), "[%s] Mentioned %s in %s\n", channel, mentioned_channel, channel);
                            append_log(logentry);
                        } else {
                            fprintf(stderr, "[DEBUG] Invalid or same channel mentioned: %s\n", mentioned_channel);
                        }
                    }

                    const char *resp = get_response_from_text(clean_msg);
                    if (resp) {
                        snprintf(msg, sizeof(msg), "PRIVMSG %s :%s\r\n", channel, resp);
                        send_irc(sockfd, msg);
                    } else {
                        char *gpt_resp = query_openai(clean_msg, channel, sockfd);
                        if (gpt_resp && strlen(gpt_resp) > 0) {
                            snprintf(msg, sizeof(msg), "PRIVMSG %s :%s\r\n", channel, gpt_resp);
                            send_irc(sockfd, msg);
                        }
                    }
                }
            }
        }
    }
    close(sockfd);
    fprintf(stderr, "[DEBUG] Bot terminating: %s\n", channel);
    exit(0);
}

void check_alive_processes() {
    for (int i = 0; i < channel_count; i++) {
        time_t now = time(NULL);
        if (last_alive[i] > 0 && (now - last_alive[i]) > ALIVE_TIMEOUT) {
            fprintf(stderr, "[ERROR] Channel %s unresponsive for %d seconds, restarting (PID: %d)\n", channels[i], ALIVE_TIMEOUT, bot_pids[i]);
            kill(bot_pids[i], SIGTERM);
            waitpid(bot_pids[i], NULL, 0);
            pid_t pid = fork();
            if (pid == 0) {
                run_bot(channels[i], i, alive_pipe_fd[i][0]);
                exit(0);
            } else {
                bot_pids[i] = pid;
                last_alive[i] = now;
                char logentry[1024];
                snprintf(logentry, sizeof(logentry), "[%s] Bot restarted\n", channels[i]);
                append_log(logentry);
            }
        }
    }
}

int main() {
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, handle_sigterm);
    signal(SIGCHLD, handle_sigchld);

    curl_global_init(CURL_GLOBAL_ALL);

    for (int i = 0; i < MAX_CHANNELS; i++) {
        authenticated_users[i][0] = '\0';
        bot_pids[i] = 0;
        last_alive[i] = 0;
    }

    shm_unlink(SHM_NAME);
    sem_unlink(SEM_NAME);

    int shm_fd = shm_open(SHM_NAME, O_CREAT | O_RDWR, 0666);
    if (shm_fd == -1) {
        fprintf(stderr, "[ERROR] shm_open\n");
        curl_global_cleanup();
        exit(1);
    }
    ftruncate(shm_fd, SHM_SIZE);
    shm_ptr = (char*)mmap(NULL, SHM_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
    if (shm_ptr == MAP_FAILED) {
        perror("[ERROR] mmap failed");
        curl_global_cleanup();
        exit(1);
    }

    memset(shm_ptr, 0, SHM_SIZE);

    ignored_users = (char(*)[32])(shm_ptr + LOG_SIZE + AUTH_STATE_SIZE);
    ignored_count_ptr = (int*)(shm_ptr + LOG_SIZE + AUTH_STATE_SIZE + IGNORED_USERS_SIZE);


    sem = sem_open(SEM_NAME, O_CREAT, 0666, 1);
    if (sem == SEM_FAILED) {
        perror("[ERROR] sem_open");
        curl_global_cleanup();
        exit(1);
    }

    if (pipe(pipe_fd) == -1 || pipe(topic_pipe_fd) == -1 || pipe(notify_pipe_fd) == -1) {
        perror("[ERROR] pipe");
        curl_global_cleanup();
        exit(1);
    }
    for (int i = 0; i < MAX_CHANNELS; i++) {
        if (pipe(alive_pipe_fd[i]) == -1) {
            perror("[ERROR] alive_pipe_fd");
            curl_global_cleanup();
            exit(1);
        }
    }

    channel_count = read_channels(channels);

    pid_t alive_pinger = fork();
    if (alive_pinger == 0) {
        for (int i = 0; i < channel_count; i++) {
            close(alive_pipe_fd[i][0]);
        }
        while (true) {
            sleep(30);
            for (int i = 0; i < channel_count; i++) {
                char buf[64];
                snprintf(buf, sizeof(buf), "%.60s", channels[i]);
                write(alive_pipe_fd[i][1], buf, strlen(buf) + 1);
            }
        }
    }

    pid_t bot_checker = fork();
    if (bot_checker == 0) {
        while (true) {
            sleep(60);
            check_alive_processes();
        }
        exit(0);
    }

    for (int i = 0; i < channel_count; i++) {
        pid_t pid = fork();
        if (pid == 0) {
            close(alive_pipe_fd[i][1]);
            while (1) {
                run_bot(channels[i], i, alive_pipe_fd[i][0]);
                fprintf(stderr, "[WATCHDOG] Bot crashed or disconnected, restarting: %s\n", channels[i]);
                sleep(5);
            }
            exit(0);
        } else {
            bot_pids[i] = pid;
            last_alive[i] = time(NULL);
        }
        sleep(1);
    }

    close(pipe_fd[0]);
    close(pipe_fd[1]);
    close(topic_pipe_fd[0]);
    close(notify_pipe_fd[0]);
    for (int i = 0; i < channel_count; i++) {
        close(alive_pipe_fd[i][0]);
        close(alive_pipe_fd[i][1]);
    }

    while (true) sleep(1);
    return 0;
}