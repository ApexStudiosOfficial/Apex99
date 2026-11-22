/* contest.c - a console test: wsprintf, the console API, line input */
#include <windows.h>
static HANDLE Out;
static void Say(const char *s) { DWORD n; WriteConsoleA(Out, s, lstrlenA(s), &n, NULL); }
void mainCRTStartup(void)
{
    char buf[256], name[64] = "Nobody";
    DWORD n;
    Out = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    SetConsoleTitleA("Console test");
    wsprintfA(buf, "wsprintfA: [%s] [%d] [%5d] [%-5d] [%x] [%c] [%S]\r\n", name, 42, 7, 7, 255, 'Z', L"wide");
    Say(buf);
    SetConsoleTextAttribute(Out, FOREGROUND_GREEN | FOREGROUND_INTENSITY);
    Say("Green text.\r\n");
    SetConsoleTextAttribute(Out, FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE);
    Say("What is your name? ");
    if (ReadConsoleA(in, buf, sizeof(buf) - 1, &n, NULL)) {
        buf[n] = 0;
        while (n && (buf[n - 1] == '\r' || buf[n - 1] == '\n')) buf[--n] = 0;
        char line[300];
        wsprintfA(line, "Hello, %s! (%d characters)\r\n", buf, (int)n);
        Say(line);
    }
    ExitProcess(0);
}
