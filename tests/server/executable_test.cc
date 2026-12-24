#include "server_fixture.h"

using namespace server_test;

static void CheckServing(uint16_t port, const char *message) {
    int client = Connect(port);
    Check(client >= 0, message);
    SendRequest(client, "/jpip?cid=ffffffffffffffffffffffffffffffff");
    Check(ReadResponse(client).headers.find("503 Service Unavailable") != string::npos,
          message);
    close(client);
}

// Run the real program with the default SIGPIPE action, which this harness
// ignores, and close the reader of its standard output.
int main() {
    InitializeHarness();
    char directory_template[] = "/tmp/esajpip-executable-XXXXXX";
    Check(mkdtemp(directory_template) != NULL,
          "Could not create the executable test directory");
    string directory = directory_template;
    test_directory = directory;
    uint16_t port = ReservePort();
    string config =
            "[listen]\nport = " + to_string(port) + "\naddress = 127.0.0.1\n"
            "[jpip]\nimage_directory = " + directory + "\nchunk_size = 128\n"
            "[connections]\ninitial_timeout = 5\ntimeout = 5\nlimit = 8\n"
            "[channels]\nlimit = 2\n"
            "[logging]\ndirectory =\nfile_enabled = false\nrequests = false\n";
    WriteFile(directory + "/server.ini", config.data(), config.size());

    int output[2];
    Check(pipe(output) == 0, "Could not create the output pipe");
    pid_t pid = fork();
    Check(pid >= 0, "Could not create the server process");
    if (pid == 0) {
        setpgid(0, 0);
        signal(SIGPIPE, SIG_DFL);
        if (dup2(output[1], STDOUT_FILENO) < 0 || chdir(directory.c_str()) != 0)
            _exit(126);
        // An inherited reader would keep the pipe open.
        close(output[0]);
        close(output[1]);
        execl(ESAJPIP_EXECUTABLE, ESAJPIP_EXECUTABLE, static_cast<char *>(NULL));
        _exit(127);
    }
    setpgid(pid, pid);
    child_pids[0] = pid;
    close(output[1]);

    CheckServing(port, "The server did not start");
    close(output[0]);
    // Each connection logs, so a fatal write would end the server in between.
    for (int i = 0; i < 3; ++i) {
        CheckServing(port, "Closing its output ended the server");
        this_thread::sleep_for(chrono::milliseconds(50));
    }
    Check(kill(pid, SIGTERM) == 0, "Could not stop the server");
    int status = WaitForServer(pid);
    Check(WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "The server did not stop cleanly without its output");
    RemoveDirectory(directory);
    return EXIT_SUCCESS;
}
