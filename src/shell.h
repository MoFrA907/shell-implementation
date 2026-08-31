#ifndef SHELL_H
#define SHELL_H

#include <string>
#include <vector>
#include <unistd.h>
#include <csignal>

// ---------- job control ----------

struct Job {
    int job_number;
    pid_t pid;   // pid of the last stage (used for job identity/status)
    pid_t pgid;  // process group shared by every stage of the job
    std::string command;
    std::string status; // "Running" or "Stopped"
};

extern std::vector<Job> jobs_list;
extern int next_job_number;
extern volatile sig_atomic_t foreground_pgid;

Job* find_job_by_number(int n);
void reap_jobs();
void print_job_line(const Job &job, char marker);
char job_marker(size_t i, size_t n);

// ---------- signals ----------

void install_signal_handlers();
void forward_signal(int sig);
void wait_for_foreground(pid_t pgid, std::vector<pid_t> pids, const std::string &job_command);

// ---------- parsing ----------

std::vector<std::string> parse_input(const std::string &input);
std::vector<std::vector<std::string>> split_pipeline(const std::vector<std::string> &tokens);

// ---------- redirection ----------

struct Redirect {
    int target_fd;
    std::string file;
    bool append;
};

std::vector<Redirect> extract_redirects(std::vector<std::string> &tokens);

// ---------- path / builtins helpers ----------

std::string find_in_path(const std::string &name);
void retrieve_path();

// ---------- execution ----------

void run_pipeline(std::vector<std::vector<std::string>> &commands, bool is_background,
                   const std::string &job_command);

#endif // SHELL_H
