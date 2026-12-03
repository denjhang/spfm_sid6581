// browser_panels.h - 四个保留面板的声明
//
// 这三个函数逐字来自参考工程 src/core/gui_renderer_impl.cpp 的
// RenderMIDIPlayer（File Browser 段）/ RenderLog / RenderMIDIFolderHistory，
// 只改了名字和取数来源。

#ifndef BROWSER_PANELS_H
#define BROWSER_PANELS_H

void RenderFileBrowserPanel();
void RenderLogPanel();
void RenderFolderHistoryPanel();

#endif // BROWSER_PANELS_H
