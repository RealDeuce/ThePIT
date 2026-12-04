#include <winsock2.h>
#include <windows.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

static int write_drop_file(SOCKET link, const char *node, const char *player)
{
    char path[64];
    snprintf(path, sizeof path, "NODE%s/door32.sys", node);
    FILE *file = fopen(path, "w");
    if (!file) {
        perror(path);
        return 0;
    }
    int written = fprintf(file, "2\n%" PRIuPTR "\n38400\nTest BBS\n1\n%s\n%s\n20\n20\n%s\n1\n",
        (uintptr_t)link, player, player, node);
    return fclose(file) == 0 && written > 0;
}

static int launch_door(SOCKET link, const char *node)
{
    DWORD code = 12;
    HANDLE job = CreateJobObjectA(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits)) {
        fprintf(stderr, "Cannot configure the Windows test job (%lu).\n", GetLastError());
        closesocket(link);
        if (job)
            CloseHandle(job);
        return code;
    }

    char command[96];
    snprintf(command, sizeof command, "PIT.EXE /NODE=%s /PATH=NODE%s /NOMUSIC", node, node);
    STARTUPINFOA startup = {0};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION child;
    BOOL started = CreateProcessA("PIT.EXE", command, NULL, NULL, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW, NULL, NULL,
        &startup, &child);
    DWORD error = started ? ERROR_SUCCESS : GetLastError();
    closesocket(link);
    if (!started) {
        fprintf(stderr, "Cannot launch PIT.EXE (%lu).\n", error);
    } else {
        if (!AssignProcessToJobObject(job, child.hProcess) || ResumeThread(child.hThread) == (DWORD)-1) {
            fprintf(stderr, "Cannot start PIT.EXE in the test job (%lu).\n", GetLastError());
            TerminateProcess(child.hProcess, code);
        } else if (WaitForSingleObject(child.hProcess, INFINITE) == WAIT_OBJECT_0) {
            GetExitCodeProcess(child.hProcess, &code);
        }
        CloseHandle(child.hThread);
        CloseHandle(child.hProcess);
    }
    CloseHandle(job);
    return (int)code;
}

int main(int argc, char **argv)
{
    if (argc != 4) {
        fputs("Usage: launcher port node player\n", stderr);
        return 10;
    }
    WSADATA data;
    int status = WSAStartup(MAKEWORD(2, 2), &data);
    if (status) {
        fprintf(stderr, "Winsock initialization failed (%d).\n", status);
        return 11;
    }
    status = 11;
    SOCKET link = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in address = {0};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons((unsigned short)atoi(argv[1]));
    if (link == INVALID_SOCKET || connect(link, (struct sockaddr *)&address, sizeof address) != 0) {
        fprintf(stderr, "Cannot connect to the replay listener (%d).\n", WSAGetLastError());
    } else if (!SetHandleInformation((HANDLE)link, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)) {
        fprintf(stderr, "Cannot make the Winsock handle inheritable (%lu).\n", GetLastError());
    } else if (write_drop_file(link, argv[2], argv[3])) {
        status = launch_door(link, argv[2]);
        link = INVALID_SOCKET;  /* The parent must release its copy before waiting. */
    }
    if (link != INVALID_SOCKET)
        closesocket(link);
    WSACleanup();
    return status;
}
