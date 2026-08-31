#include "shell.h"

#include <iostream>
#include <sstream>
#include <sys/wait.h>
#include <fcntl.h>
#include <filesystem>
#include <algorithm>
#include <csignal>
#include <cstring>
#include <cerrno>

std::vector<Job> jobs_list;
int next_job_number = 1;
volatile sig_atomic_t foreground_pgid = 0;

// ---------- parsing ----------

std::vector<std::string> parse_input(const std::string &input) {
    std::vector<std::string> tokens;
    std::string current;
    char quote_type = '\0';
    bool has_content = false;
    bool escape_sequence = false;

    for (char c : input) {
        if (quote_type == '\0') {
            if (escape_sequence) {
                current += c;
                escape_sequence = false;
                has_content = true;
                continue;
            }
            if (c == '\\') {
                escape_sequence = true;
                continue;
            }
            if (c == '\'' || c == '"') {
                quote_type = c;
                has_content = true;
            } else if (c == ' ') {
                if (has_content) {
                    tokens.push_back(current);
                    current.clear();
                    has_content = false;
                }
            } else {
                current += c;
                has_content = true;
            }
        } else {
            if (quote_type == '\"') {
                if (escape_sequence) {
                    current += c;
                    escape_sequence = false;
                    has_content = true;
                    continue;
                }
                if (c == '\\') {
                    escape_sequence = true;
                    continue;
                }
            }
            if (c == quote_type) {
                quote_type = '\0';
            } else {
                current += c;
            }
        }
    }
    if (has_content) {
        tokens.push_back(current);
    }

    return tokens;
}

std::vector<std::vector<std::string>> split_pipeline(const std::vector<std::string> &tokens) {
    std::vector<std::vector<std::string>> commands;
    std::vector<std::string> current;

    for (const auto &tok : tokens) {
        if (tok == "|") {
            commands.push_back(current);
            current.clear();
        } else {
            current.push_back(tok);
        }
    }
    commands.push_back(current);
    return commands;
}

std::string find_in_path(const std::string &name) {
    const char *path_var = std::getenv("PATH");
    if (!path_var)
        return "";

    std::istringstream path_stream(path_var);
    std::string dir;

    while (std::getline(path_stream, dir, ':')) {
        std::string file_path = dir + "/" + name;
        if (access(file_path.c_str(), F_OK) == 0 &&
            access(file_path.c_str(), X_OK) == 0) {
            return file_path;
        }
    }
    return "";
}

// ---------- redirection ----------

std::vector<Redirect> extract_redirects(std::vector<std::string> &tokens) {
    std::vector<Redirect> redirects;

    for (size_t i = 0; i < tokens.size(); /* no auto-increment */) {
        int target_fd = -1;
        bool append = false;
        if (tokens[i] == ">" || tokens[i] == "1>") {
            target_fd = 1;
        } else if (tokens[i] == "2>") {
            target_fd = 2;
        } else if (tokens[i] == ">>" || tokens[i] == "1>>") {
            target_fd = 1;
            append = true;
        } else if (tokens[i] == "2>>") {
            target_fd = 2;
            append = true;
        }

        if (target_fd == -1) {
            ++i;
            continue;
        }

        if (i + 1 >= tokens.size()) {
            std::cerr << "syntax error: expected filename after '" << tokens[i] << "'\n";
            tokens.clear();
            redirects.clear();
            return redirects;
        }

        redirects.push_back({target_fd, tokens[i + 1], append});
        tokens.erase(tokens.begin() + i, tokens.begin() + i + 2);
    }

    return redirects;
}

void retrieve_path() {
    std::cout << std::filesystem::current_path().string() << std::endl;
}

// ---------- job list display ----------

char job_marker(size_t i, size_t n) {
    if (n >= 1 && i == n - 1) return '+';
    if (n >= 2 && i == n - 2) return '-';
    return ' ';
}

void print_job_line(const Job &job, char marker) {
    std::string status_field = job.status;
    if (status_field.size() < 24)
        status_field += std::string(24 - status_field.size(), ' ');

    std::cout << "[" << job.job_number << "]" << marker << "  "
              << status_field
              << job.command;
    if (job.status == "Running")
        std::cout << " &";
    std::cout << "\n";
}

Job* find_job_by_number(int n) {
    for (auto &j : jobs_list)
        if (j.job_number == n)
            return &j;
    return nullptr;
}

void reap_jobs() {
    size_t n = jobs_list.size();

    for (size_t i = 0; i < n; ++i) {
        Job &job = jobs_list[i];
        if (job.status != "Running")
            continue;

        int status;
        pid_t result = waitpid(job.pid, &status, WNOHANG | WUNTRACED);
        if (result == job.pid) {
            if (WIFSTOPPED(status)) {
                job.status = "Stopped";
            } else if (WIFEXITED(status) || WIFSIGNALED(status)) {
                job.status = "Done";
                print_job_line(job, job_marker(i, n));
            }
        }
    }

    jobs_list.erase(
        std::remove_if(jobs_list.begin(), jobs_list.end(),
            [](const Job &j) { return j.status == "Done"; }),
        jobs_list.end());

    if (jobs_list.empty()) {
        next_job_number = 1;
    }
}

// ---------- signal handling ----------

void forward_signal(int sig) {
    if (foreground_pgid != 0) {
        kill(-foreground_pgid, sig);
    }
}

void install_signal_handlers() {
    struct sigaction sa{};
    sa.sa_handler = forward_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTSTP, &sa, nullptr);

    signal(SIGTTOU, SIG_IGN);
    signal(SIGTTIN, SIG_IGN);
}

void wait_for_foreground(pid_t pgid, std::vector<pid_t> pids, const std::string &job_command) {
    pid_t shell_pgid = getpgrp();
    foreground_pgid = pgid;
    tcsetpgrp(STDIN_FILENO, pgid);

    int status;
    bool stopped = false;
    pid_t last_pid = pids.back();

    for (pid_t pid : pids) {
        pid_t result;
        do {
            result = waitpid(pid, &status, WUNTRACED);
        } while (result == -1 && errno == EINTR);

        if (result == pid && WIFSTOPPED(status) && pid == last_pid) {
            stopped = true;
        }
    }

    tcsetpgrp(STDIN_FILENO, shell_pgid);
    foreground_pgid = 0;

    if (stopped) {
        int job_number = next_job_number++;
        jobs_list.push_back({job_number, last_pid, pgid, job_command, "Stopped"});
        std::cout << "\n[" << job_number << "]+  Stopped                 " << job_command << "\n";
    }
}

// ---------- pipeline execution ----------

void run_pipeline(std::vector<std::vector<std::string>> &commands, bool is_background,
                   const std::string &job_command) {
    size_t n = commands.size();
    std::vector<std::vector<Redirect>> redirects(n);
    for (size_t i = 0; i < n; ++i) {
        redirects[i] = extract_redirects(commands[i]);
        if (commands[i].empty()) {
            std::cerr << "syntax error near unexpected token '|'\n";
            return;
        }
    }

    std::vector<int> pipefds((n - 1) * 2);
    for (size_t i = 0; i < n - 1; ++i) {
        if (pipe(&pipefds[i * 2]) == -1) {
            perror("pipe");
            return;
        }
    }

    std::vector<pid_t> pids;
    pid_t pgid = 0;

    for (size_t i = 0; i < n; ++i) {
        std::string full_path = find_in_path(commands[i][0]);
        bool is_builtin_stage = (commands[i][0] == "pwd" || commands[i][0] == "cd" ||
                                  commands[i][0] == "echo" || commands[i][0] == "type" ||
                                  commands[i][0] == "jobs");

        if (!is_builtin_stage && full_path.empty()) {
            std::cerr << commands[i][0] << ": command not found\n";
            for (int fd : pipefds) close(fd);
            for (pid_t p : pids) kill(p, SIGKILL);
            for (pid_t p : pids) waitpid(p, nullptr, 0);
            return;
        }

        pid_t pid = fork();
        if (pid < 0) {
            perror("fork");
            continue;
        }

        if (pid == 0) {
            pid_t my_pgid = pgid == 0 ? getpid() : pgid;
            setpgid(0, my_pgid);

            signal(SIGINT, SIG_DFL);
            signal(SIGTSTP, SIG_DFL);
            signal(SIGTTOU, SIG_DFL);
            signal(SIGTTIN, SIG_DFL);

            if (i > 0) dup2(pipefds[(i - 1) * 2], STDIN_FILENO);
            if (i < n - 1) dup2(pipefds[i * 2 + 1], STDOUT_FILENO);
            for (int fd : pipefds) close(fd);

            for (const auto &r : redirects[i]) {
                int flags = O_WRONLY | O_CREAT | (r.append ? O_APPEND : O_TRUNC);
                int fd = open(r.file.c_str(), flags, 0644);
                if (fd == -1) { perror("open"); _exit(1); }
                dup2(fd, r.target_fd);
                close(fd);
            }

            if (is_builtin_stage) {
                if (commands[i][0] == "pwd") {
                    retrieve_path();
                } else if (commands[i][0] == "echo") {
                    std::string output;
                    for (size_t k = 1; k < commands[i].size(); k++) {
                        if (k > 1) output += " ";
                        output += commands[i][k];
                    }
                    std::cout << output << "\n";
                }
                _exit(0);
            }

            std::vector<char*> args;
            args.push_back(const_cast<char*>(commands[i][0].c_str()));
            for (size_t k = 1; k < commands[i].size(); ++k) {
                args.push_back(const_cast<char*>(commands[i][k].c_str()));
            }
            args.push_back(nullptr);

            execv(full_path.c_str(), args.data());
            std::cerr << commands[i][0] << ": command not found\n";
            _exit(1);
        }

        if (i == 0) pgid = pid;
        setpgid(pid, pgid);
        pids.push_back(pid);
    }

    for (int fd : pipefds) close(fd);

    if (is_background) {
        int job_number = next_job_number++;
        jobs_list.push_back({job_number, pids.back(), pgid, job_command, "Running"});
        std::cout << "[" << job_number << "] " << pids.back() << std::endl;
        for (size_t i = 0; i + 1 < pids.size(); ++i) {
            int st;
            waitpid(pids[i], &st, WNOHANG);
        }
    } else {
        wait_for_foreground(pgid, pids, job_command);
    }
}
