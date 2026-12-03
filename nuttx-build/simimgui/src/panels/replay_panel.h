// replay_panel.h - 回放模式的 LeftPane（对应 h5 的左栏）

#ifndef REPLAY_PANEL_H
#define REPLAY_PANEL_H

namespace ReplayPanel {

// LeftPane 里画
void Render();

// 每帧调一次，推进播放定时器（dt 秒）
void Tick(double dt);

} // namespace ReplayPanel

#endif
