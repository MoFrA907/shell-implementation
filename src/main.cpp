#include "shell.h"

#include <iostream>
#include <fcntl.h>
#include <filesystem>
#include <algorithm>
#include <csignal>

int main() {
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;

    setpgid(0, 0);
    tcsetpgrp(STDIN_FILENO, getpgrp());
    install_signal_handlers();

    std::string input;

    while (true) {
        reap_jobs();
        std::cout << "$ ";
        if (!std::getline(std::cin, input)) {
            if (std::cin.eof()) break;
            std::cin.clear();
            continue;
        }

        if (input == "exit")
            break;

        std::vector<std::string> raw_tokens = parse_input(input);
        if (raw_tokens.empty())
            continue;

        bool is_background = false;
        if (!raw_tokens.empty() && raw_tokens.back() == "&") {
            is_background = true;
            raw_tokens.pop_back();
        }

        std::string job_command;
        for (size_t i = 0; i < raw_tokens.size(); ++i) {
            if (i > 0) job_command += " ";
            job_command += raw_tokens[i];
        }

        auto commands = split_pipeline(raw_tokens);

        if (commands.size() > 1) {
            run_pipeline(commands, is_background, job_command);
            continue;
        }

        std::vector<std::string> tokens = commands[0];
        std::vector<Redirect> redirects = extract_redirects(tokens);
        if (tokens.empty())
            continue;

        bool builtin_cmd = (tokens[0] == "pwd" || tokens[0] == "cd" || tokens[0] == "echo" ||
                             tokens[0] == "type" || tokens[0] == "jobs" ||
                             tokens[0] == "fg" || tokens[0] == "bg" || tokens[0] == "kill");
        std::vector<std::pair<int,int>> saved_fds;

        if (builtin_cmd && !redirects.empty()) {
            bool open_failed = false;
            for (const auto &r : redirects) {
                int flags = O_WRONLY | O_CREAT | (r.append ? O_APPEND : O_TRUNC);
                int redirect_fd = open(r.file.c_str(), flags, 0644);
                if (redirect_fd == -1) {
                    perror("open");
                    open_failed = true;
                    break;
                }
                saved_fds.push_back({r.target_fd, dup(r.target_fd)});
                dup2(redirect_fd, r.target_fd);
                close(redirect_fd);
            }
            if (open_failed) {
                for (auto &sf : saved_fds) {
                    dup2(sf.second, sf.first);
                    close(sf.second);
                }
                continue;
            }
        }

        std::string &cmd = tokens[0];

        if (cmd == "jobs") {
            reap_jobs();
            size_t n = jobs_list.size();
            for (size_t i = 0; i < n; ++i)
                print_job_line(jobs_list[i], job_marker(i, n));

        } else if (cmd == "fg") {
            Job *job = nullptr;
            if (tokens.size() >= 2) {
                job = find_job_by_number(std::stoi(tokens[1]));
            } else if (!jobs_list.empty()) {
                job = &jobs_list.back();
            }
            if (!job) {
                std::cerr << "fg: no such job\n";
            } else {
                std::cout << job->command << "\n";
                kill(-job->pgid, SIGCONT);
                job->status = "Running";
                pid_t pgid = job->pgid;
                pid_t pid = job->pid;
                std::string cmdline = job->command;
                jobs_list.erase(std::remove_if(jobs_list.begin(), jobs_list.end(),
                    [&](const Job &j) { return j.pgid == pgid; }), jobs_list.end());
                wait_for_foreground(pgid, {pid}, cmdline);
            }

        } else if (cmd == "bg") {
            Job *job = nullptr;
            if (tokens.size() >= 2) {
                job = find_job_by_number(std::stoi(tokens[1]));
            } else {
                for (auto it = jobs_list.rbegin(); it != jobs_list.rend(); ++it) {
                    if (it->status == "Stopped") { job = &(*it); break; }
                }
            }
            if (!job) {
                std::cerr << "bg: no such job\n";
            } else {
                kill(-job->pgid, SIGCONT);
                job->status = "Running";
                std::cout << "[" << job->job_number << "]+ " << job->command << " &\n";
            }

        } else if (cmd == "kill") {
            if (tokens.size() < 2) {
                std::cerr << "kill: usage: kill [-SIGNAL] %job|pid\n";
            } else {
                int sig = SIGTERM;
                size_t argi = 1;
                if (tokens[1][0] == '-') {
                    sig = std::stoi(tokens[1].substr(1));
                    argi = 2;
                }
                if (argi >= tokens.size()) {
                    std::cerr << "kill: missing pid/job\n";
                } else {
                    std::string target = tokens[argi];
                    if (!target.empty() && target[0] == '%') {
                        Job *job = find_job_by_number(std::stoi(target.substr(1)));
                        if (job) kill(-job->pgid, sig);
                        else std::cerr << "kill: no such job\n";
                    } else {
                        kill(std::stoi(target), sig);
                    }
                }
            }

        } else if (cmd == "pwd") {
            retrieve_path();
        } else if (cmd == "cd") {
            if (tokens.size() < 2) {
                std::cerr << "cd: missing argument\n";
            } else {
                std::string target = tokens[1];

                if (target == "~") {
                    const char *home = std::getenv("HOME");
                    if (home) target = home;
                    else { std::cerr << "cd: HOME not set\n"; target.clear(); }
                }

                if (!target.empty()) {
                    if (!std::filesystem::exists(target) || !std::filesystem::is_directory(target))
                        std::cout << "cd: " << target << ": No such file or directory\n";
                    else
                        std::filesystem::current_path(target);
                }
            }
        } else if (cmd == "echo") {
            std::string output;
            for (size_t i = 1; i < tokens.size(); i++) {
                if (i > 1) output += " ";
                output += tokens[i];
            }
            std::cout << output << "\n";
        } else if (cmd == "type") {
            if (tokens.size() < 2) {
                std::cerr << "type: missing argument\n";
            } else {
                std::string s = tokens[1];

                if (s == "echo" || s == "exit" || s == "type" || s == "pwd" || s == "cd" ||
                    s == "jobs" || s == "fg" || s == "bg" || s == "kill") {
                    std::cout << s << " is a shell builtin" << std::endl;
                } else {
                    std::string path = find_in_path(s);
                    if (!path.empty())
                        std::cout << s << " is " << path << "\n";
                    else
                        std::cout << s << ": not found" << std::endl;
                }
            }
        } else {
            std::vector<std::string> with_redirects = tokens;
            for (const auto &r : redirects) {
                with_redirects.push_back(r.target_fd == 1 ? (r.append ? "1>>" : ">") : (r.append ? "2>>" : "2>"));
                with_redirects.push_back(r.file);
            }
            std::vector<std::vector<std::string>> pipeline_input = { with_redirects };
            run_pipeline(pipeline_input, is_background, job_command);
        }

        if (builtin_cmd && !saved_fds.empty()) {
            std::cout.flush();
            std::cerr.flush();
            for (auto &sf : saved_fds) {
                dup2(sf.second, sf.first);
                close(sf.second);
            }
        }
    }
    return 0;
}
