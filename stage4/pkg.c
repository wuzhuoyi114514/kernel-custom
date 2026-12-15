#include <unistd.h>
#include <stdio.h>
int main(int argc, char **argv) {
    if (argc > 16) return 2;
    char *args[22] = {"python3", "-I", "-B", "/usr/lib/pkg.py"};
    for (int i = 1; i < argc; i++) args[i+3] = argv[i];
    execv("/usr/bin/python3", args);
    perror("pkg");
    return 1;
}
