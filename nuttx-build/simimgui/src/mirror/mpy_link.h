#pragma once
#include <string>

namespace MpyLink {
void Select(int com);
int Selected();
bool Open(std::string *err);
void Close();
bool Active();
bool Hardware();
unsigned char OutputFlags();
const char *OutputStatus();
float MirrorRate();
float DisplayRate();
bool Key(int key);
bool Switch(bool down);
void RequestPlayer();
// Called on the GUI thread. All steady-state serial I/O is overlapped.
int Poll(unsigned char *pixels);
}
