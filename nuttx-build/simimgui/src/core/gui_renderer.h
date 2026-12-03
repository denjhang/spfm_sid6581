// gui_renderer.h - DX11 设备 + UI 全局状态 + 窗口过程

#ifndef GUI_RENDERER_H
#define GUI_RENDERER_H

#include <windows.h>
#include <d3d11.h>
#include <string>

// ===== DX11 Device Globals =====
extern ID3D11Device*            g_pd3dDevice;
extern ID3D11DeviceContext*     g_pd3dDeviceContext;
extern IDXGISwapChain*          g_pSwapChain;
extern bool                     g_SwapChainOccluded;
extern UINT                     g_ResizeWidth;
extern UINT                     g_ResizeHeight;
extern ID3D11RenderTargetView*  g_mainRenderTargetView;

// ===== UI State Globals（RenderLogPanel 用）=====
extern bool g_autoScroll;
extern char g_logDisplayBuffer[32768];
extern size_t g_lastLogSize;
extern bool g_logScrollToBottom;

// ===== DX11 Device Management =====
bool CreateDeviceD3D(HWND hWnd);
void CleanupDeviceD3D();

// ===== Window Procedure =====
LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

#endif // GUI_RENDERER_H
