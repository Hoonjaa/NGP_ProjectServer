#pragma once

#include <winsock2.h>

DWORD WINAPI worker_thread(LPVOID arg);

void Logic();
void CheckGameState();