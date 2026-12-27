// SPDX-License-Identifier: GPL-3.0-only
//
// GakuLoader is licensed under GNU GPL version 3.
// Additional permission for independent plugins is provided under
// the GakuLoader Plugin Exception.
//
// See LICENSE and LICENSES/GakuLoader-Plugin-Exception.txt.

#pragma once
#include "Host.hpp"
#include "LanguageSettings.hpp"
#include <cstring>
#include <string>

namespace GakuLoader::ManagerStrings {
inline std::string FormatVersion(const std::string& version) {
    // A version that already carries semver build metadata ("3.6.2+gaku.1") is
    // a complete identifier: prefixes would obscure which build is installed.
    if (version.find('+') != std::string::npos) return version;
    return !version.empty() && version[0] >= '0' && version[0] <= '9' ? "v" + version : version;
}
inline const wchar_t* OpenControls() {
    static const wchar_t* const labels[] = {L"Open GakuLoader", L"打开 GakuLoader", L"開啟 GakuLoader", L"GakuLoader を開く"};
    return labels[LanguageSettings::Current()];
}
enum class Key {
    Manager, PluginList, Appearance, Hotkeys, Settings, Plugin, Version, State, Panel,
    Ready, Activated, Inactive, Failed, Yes, No, Waiting, Running, Stopping,
    Theme, Scale, Languages, Dark, Sapphire, Paper, LanguageHelp, NoHotkeys,
    Action, Name, Combo, Active, Conflict, Unbound, Edit, Reset, Unbind, Cancel, Apply,
    Capture, CaptureHelp, CaptureButton, InvalidCombo, SaveFailed, HotkeyHelp,
    Console, Trace, NextStart, PluginEnable, PluginEnableHelp, File, Hide, View, Plugins,
    SelectPanel, FailedHelp, NoPanel, Count, Runtime, SummaryHelp, ConfigFile, Saved,
    DefaultBinding, CustomBinding, ScaleLimit, AppleLight, AppleDark,
    DependencyError, Incompatible, Disabled,
    Details, SelectPluginHint, PluginId, OriginalAuthor, Maintainers, SubVersion, Channel,
    License, MinLoaderVersion, Summary, Links, Repository, ReleasePage, IssuesPage,
    OpenLink, CopyLink, Copied, Dependencies, NoDependencies, Required, Optional,
    ConflictState, Satisfied, Missing, Mismatch, CycleDegraded, RequiredBy, DisableDepWarning,
    SystemPlugins, PendingUpdatesBanner, SystemPluginDisableWarn,
    StatusDiscoveryFailed, StatusDisabledInConfig, StatusAuxiliaryDll,
    StatusRequiredDepActivationFailed, StatusActivateFailed,
    StatusOnRuntimeReadyThrew, StatusOnTickThrew, StatusOnActorTickThrew, StatusOnDesktopUiThrew,
    StatusInvalidMinLoaderVersion, StatusRequiresGakuLoader,
    StatusInvalidConflictVersionRange, StatusConflictsWith, StatusConflictsWithNoVersion,
    StatusMissingRequiredDep, StatusRequiredDepDisabled, StatusRequiredDepFailed,
    StatusInvalidVersionRange, StatusRequiredDepInvalidVersion, StatusRequiresDepVersion,
    StatusCircularRequiredDep, StatusInvalidOptionalVersionRange,
    StatusOptionalDepInvalidVersion, StatusOptionalDepExpectsVersion,
    StatusOptionalSelfCycleDegraded, StatusOptionalCycleDegraded,
    DiagWebPanelAssetsUnavailable, DiagWebPanelConfigInvalid,
    DiagWebPanelAssetsDirMissing, DiagWebPanelEntryMissing,
    VrPlugin, VrLoaded, VrUnloaded, VrPendingOn, VrPendingOff, VrRetry, VrFailedOff,
    CheckLoader, CheckingLoader, LoaderFailed, LoaderCurrent, LoaderAhead, LoaderAvailable,
    CountKeys
};
inline const char* Text(Key key) {
    static const char* const strings[][4] = {
        {"Manager", "管理器", "管理員", "マネージャー"},
        {"Plugin list", "插件列表", "外掛程式清單", "プラグイン一覧"},
        {"Appearance", "外观", "外觀", "外観"},
        {"Hotkeys", "快捷键", "快捷鍵", "ホットキー"},
        {"Settings", "设置", "設定", "設定"},
        {"Plugin", "插件", "外掛程式", "プラグイン"},
        {"Version", "版本", "版本", "バージョン"},
        {"State", "状态", "狀態", "状態"},
        {"Panel", "面板", "面板", "パネル"},
        {"runtime ready", "已就绪", "執行階段就緒", "ランタイム準備完了"},
        {"activated", "已激活", "已啟用", "有効化済み"},
        {"not activated", "未激活", "未啟用", "未有効化"},
        {"failed", "失败", "失敗", "失敗"},
        {"yes", "有", "有", "あり"}, {"no", "无", "無", "なし"},
        {"waiting for IL2CPP", "等待 IL2CPP", "等待 IL2CPP", "IL2CPP を待機中"},
        {"running", "运行中", "執行中", "実行中"},
        {"shutting down", "正在退出", "正在結束", "終了処理中"},
        {"Theme", "主题", "主題", "テーマ"},
        {"UI scale", "界面缩放", "介面縮放", "UI スケール"},
        {"Languages", "语言", "語言", "言語"},
        {"Dark", "深色", "深色", "ダーク"},
        {"Sapphire", "蓝宝石", "藍寶石", "サファイア"},
        {"Paper & Ink", "纸与墨", "紙與墨", "紙とインク"},
        {"Applies immediately to the loader and plugins supporting the language service.", "立即应用到 Loader 和支持语言服务的插件。", "立即套用至 Loader 與支援語言服務的外掛程式。", "Loader と言語サービス対応プラグインにすぐ反映されます。"},
        {"No plugin hotkeys registered.", "尚无插件注册快捷键。", "尚無外掛程式註冊快捷鍵。", "登録されたホットキーはありません。"},
        {"Action", "操作", "動作", "アクション"}, {"Name", "名称", "名稱", "名前"},
        {"Combo", "组合键", "組合鍵", "キーの組み合わせ"},
        {"active", "生效", "生效", "有効"}, {"conflict", "冲突", "衝突", "競合"},
        {"unbound", "未绑定", "未綁定", "未割り当て"},
        {"Edit", "修改", "修改", "変更"}, {"Reset", "恢复默认", "還原預設", "既定に戻す"},
        {"Unbind", "解除绑定", "解除綁定", "割り当て解除"},
        {"Cancel", "取消", "取消", "キャンセル"}, {"Apply", "应用", "套用", "適用"},
        {"Rebind hotkey", "重新设置快捷键", "重新設定快捷鍵", "ホットキーの変更"},
        {"Type a combo (Ctrl+M), or capture keys. F1 is reserved. Esc cancels capture.", "输入组合键（Ctrl+M）或录入按键。F1 已保留；Esc 取消录入。", "輸入組合鍵（Ctrl+M）或擷取按鍵。F1 已保留；Esc 取消擷取。", "Ctrl+M などを入力するか、キーを記録します。F1 は予約済み。Esc で記録を中止します。"},
        {"Capture keys", "录入按键", "擷取按鍵", "キーを記録"},
        {"Invalid combo or reserved F1.", "组合键无效或使用了保留的 F1。", "組合鍵無效或使用了保留的 F1。", "無効な組み合わせ、または予約済みの F1 です。"},
        {"Could not save GakuLoader\\Configs\\gakuloader.ini. Check write permissions and retry.", "无法保存 GakuLoader\\Configs\\gakuloader.ini，请检查写入权限后重试。", "無法儲存 GakuLoader\\Configs\\gakuloader.ini，請檢查寫入權限後重試。", "GakuLoader\\Configs\\gakuloader.ini を保存できませんでした。書き込み権限を確認して再試行してください。"},
        {"Changes apply immediately and are saved. Conflicting bindings stop dispatching until reassigned. F1 opens or hides the manager.", "修改立即生效并保存。冲突的绑定会暂停触发，直到重新设置。F1 打开或隐藏管理器。", "修改立即生效並儲存。衝突的綁定會暫停觸發，直到重新設定。F1 開啟或隱藏管理員。", "変更はすぐ反映・保存されます。競合したキーは再設定まで無効になります。F1 で管理画面を表示・非表示にします。"},
        {"Show console", "显示控制台", "顯示主控台", "コンソールを表示"},
        {"Diagnostic trace", "诊断跟踪", "診斷追蹤", "診断トレース"},
        {"Takes effect on the next game start.", "下次启动游戏时生效。", "下次啟動遊戲時生效。", "次回のゲーム起動時に反映されます。"},
        {"Enabled plugins", "启用的插件", "啟用的外掛程式", "有効なプラグイン"},
        {"Enable or disable discovered DLLs for the next game start.", "设置已发现 DLL 在下次游戏启动时是否启用。", "設定已找到的 DLL 在下次遊戲啟動時是否啟用。", "検出された DLL の次回起動時の有効・無効を設定します。"},
        {"File", "文件", "檔案", "ファイル"}, {"Hide controls", "隐藏窗口", "隱藏視窗", "ウィンドウを隠す"},
        {"View", "视图", "檢視", "表示"}, {"Plugins", "插件", "外掛程式", "プラグイン"},
        {"Select the manager or a plugin from the navigation.", "从左侧选择管理器或插件。", "從左側選擇管理員或外掛程式。", "左側から管理画面またはプラグインを選択してください。"},
        {"This plugin failed. Consult the loader log.", "插件运行失败，请查看 Loader 日志。", "外掛程式執行失敗，請查看 Loader 記錄。", "プラグインが失敗しました。Loader のログを確認してください。"},
        {"This plugin has no desktop control panel.", "此插件没有桌面控制面板。", "此外掛程式沒有桌面控制面板。", "このプラグインには操作パネルがありません。"},
        {"Plugins", "插件数", "外掛程式數", "プラグイン数"},
        {"Runtime", "运行时", "執行階段", "ランタイム"},
        {"Registered plugins and their current lifecycle state.", "已注册插件及其当前生命周期状态。", "已註冊外掛程式及其目前生命週期狀態。", "登録プラグインと現在のライフサイクル状態です。"},
        {"Config file", "配置文件", "設定檔", "設定ファイル"},
        {"Saved", "已保存", "已儲存", "保存済み"},
        {"default", "默认", "預設", "既定"}, {"custom", "自定义", "自訂", "カスタム"},
        {"This UI scale and DPI combination exceeds the font atlas limit. The previous scale is retained.", "此界面缩放与 DPI 组合超出字体贴图上限，已保留之前的缩放。", "此介面縮放與 DPI 組合超出字型貼圖上限，已保留先前的縮放。", "UI スケールと DPI の組み合わせがフォント上限を超えたため、以前の倍率を維持します。"},
        {"Apple Light", "Apple 浅色", "Apple 淺色", "Apple ライト"},
        {"Apple Dark", "Apple 深色", "Apple 深色", "Apple ダーク"},
        {"dependency error", "依赖错误", "相依性錯誤", "依存関係エラー"},
        {"incompatible", "不兼容", "不相容", "非互換"},
        {"disabled", "已禁用", "已停用", "無効"},
        {"Plugin details", "插件详情", "外掛程式詳細資料", "プラグイン詳細"},
        {"Select a plugin", "选择插件", "選擇外掛", "プラグインを選択"},
        {"Plugin ID", "插件 ID", "外掛程式 ID", "プラグイン ID"},
        {"Original author", "原作者", "原作者", "原作者"},
        {"Maintainers", "维护者", "維護者", "メンテナー"},
        {"Sub-version", "子版本", "子版本", "サブバージョン"},
        {"Channel", "发布通道", "發佈通道", "チャンネル"},
        {"License", "许可证", "授權條款", "ライセンス"},
        {"Min loader", "最低 Loader 版本", "最低 Loader 版本", "必要 Loader"},
        {"Summary", "简介", "摘要", "概要"},
        {"Links", "相关链接", "相關連結", "リンク"},
        {"Repository", "代码仓库", "程式碼存放庫", "リポジトリ"},
        {"Releases", "发布页面", "發佈頁面", "リリース"},
        {"Issues", "问题反馈", "問題回報", "不具合報告"},
        {"Open", "打开", "開啟", "開く"},
        {"Copy", "复制", "複製", "コピー"},
        {"Copied", "已复制", "已複製", "コピー済み"},
        {"Dependencies", "依赖项", "相依性", "依存関係"},
        {"No declared dependencies.", "无声明的依赖项。", "無宣告的相依性。", "宣言された依存関係はありません。"},
        {"Required", "必需", "必要", "必須"},
        {"Optional", "可选", "選用", "任意"},
        {"Conflict", "冲突", "衝突", "競合"},
        {"Satisfied", "已满足", "已滿足", "充足"},
        {"Missing", "缺失", "遺失", "不足"},
        {"Version mismatch", "版本不匹配", "版本不相符", "バージョン不一致"},
        {"cycle degraded", "循环依赖降级", "循環相依降級", "循環依存縮退"},
        {"Required by", "被以下插件依赖", "被以下外掛程式相依", "依存元プラグイン"},
        {"Disabling this plugin will prevent dependent plugins from activating on the next start.", "禁用此插件将导致依赖它的插件在下次启动时无法激活。", "停用此外掛程式將導致相依於它的外掛程式在下次啟動時無法啟用。", "このプラグインを無効にすると、依存するプラグインが次回起動時に有効化されなくなります。"},
        {"System plugins", "系统插件", "系統外掛程式", "システムプラグイン"},
        {"Pending updates (restart to apply)", "有待应用的更新（重启后生效）", "有待套用的更新（重啟後生效）", "適用待ちの更新があります（再起動で反映）"},
        {"System plugin: disabling it may stop built-in management features such as the plugin marketplace.", "系统插件：禁用它可能会停用插件市场等内置管理功能。", "系統外掛程式：停用它可能會停用外掛程式市集等內建管理功能。", "システムプラグイン：無効にするとプラグインマーケット等の管理機能が停止します。"},
        {"Failed to load or rejected during discovery", "加载失败或在发现阶段被拒绝", "載入失敗或在探索階段遭拒絕", "読み込み失敗、または検出時に拒否されました"},
        {"Disabled in gakuloader.ini", "已在 gakuloader.ini 中禁用", "已在 gakuloader.ini 中停用", "gakuloader.ini で無効化されています"},
        {"Auxiliary DLL", "辅助 DLL", "輔助 DLL", "補助 DLL"},
        {"Required dependency failed activation: {0}", "必需依赖激活失败：{0}", "必要相依項目啟用失敗：{0}", "必須依存の有効化に失敗しました：{0}"},
        {"activate() failed (status={0})", "activate() 失败（状态={0}）", "activate() 失敗（狀態={0}）", "activate() に失敗しました（状態={0}）"},
        {"onRuntimeReady threw across ABI", "onRuntimeReady 跨越 ABI 抛出异常", "onRuntimeReady 跨越 ABI 擲出例外", "onRuntimeReady が ABI 境界で例外を送出しました"},
        {"onTick threw across ABI", "onTick 跨越 ABI 抛出异常", "onTick 跨越 ABI 擲出例外", "onTick が ABI 境界で例外を送出しました"},
        {"onActorTick threw across ABI", "onActorTick 跨越 ABI 抛出异常", "onActorTick 跨越 ABI 擲出例外", "onActorTick が ABI 境界で例外を送出しました"},
        {"onDesktopUi threw across ABI", "onDesktopUi 跨越 ABI 抛出异常", "onDesktopUi 跨越 ABI 擲出例外", "onDesktopUi が ABI 境界で例外を送出しました"},
        {"Invalid minLoaderVersion: {0}", "无效的 minLoaderVersion：{0}", "無效的 minLoaderVersion：{0}", "無効な minLoaderVersion：{0}"},
        {"Requires GakuLoader {0} (current {1})", "需要 GakuLoader {0}（当前 {1}）", "需要 GakuLoader {0}（目前 {1}）", "GakuLoader {0} が必要です（現在 {1}）"},
        {"Invalid conflict version range '{0}' for {1}", "{1} 的冲突版本范围 '{0}' 无效", "{1} 的衝突版本範圍 '{0}' 無效", "{1} の競合バージョン範囲 '{0}' が無効です"},
        {"Conflicts with {0} ({1})", "与 {0}（{1}）冲突", "與 {0}（{1}）衝突", "{0}（{1}）と競合しています"},
        {"Conflicts with {0}", "与 {0} 冲突", "與 {0} 衝突", "{0} と競合しています"},
        {"Missing required dependency: {0}", "缺少必需依赖：{0}", "缺少必要相依項目：{0}", "必須依存が見つかりません：{0}"},
        {"Required dependency is disabled: {0}", "必需依赖已禁用：{0}", "必要相依項目已停用：{0}", "必須依存が無効です：{0}"},
        {"Required dependency failed: {0}", "必需依赖失败：{0}", "必要相依項目失敗：{0}", "必須依存が失敗しました：{0}"},
        {"Invalid version range '{0}' for {1}", "{1} 的版本范围 '{0}' 无效", "{1} 的版本範圍 '{0}' 無效", "{1} のバージョン範囲 '{0}' が無効です"},
        {"Required dependency {0} has invalid version '{1}'", "必需依赖 {0} 的版本号 '{1}' 无效", "必要相依項目 {0} 的版本號 '{1}' 無效", "必須依存 {0} のバージョン '{1}' が無効です"},
        {"Requires {0} {1} (found {2})", "需要 {0} {1}（当前 {2}）", "需要 {0} {1}（目前 {2}）", "{0} {1} が必要です（現在 {2}）"},
        {"Circular required dependency", "存在必需循环依赖", "存在必要循環相依", "必須依存の循環参照があります"},
        {"Invalid optional version range '{0}' for {1}", "可选依赖 {1} 的版本范围 '{0}' 无效", "選用相依項目 {1} 的版本範圍 '{0}' 無效", "任意依存 {1} のバージョン範囲 '{0}' が無効です"},
        {"Optional dependency {0} has invalid version '{1}'", "可选依赖 {0} 的版本号 '{1}' 无效", "選用相依項目 {0} 的版本號 '{1}' 無效", "任意依存 {0} のバージョン '{1}' が無効です"},
        {"Optional dependency {0} expects {1} (found {2})", "可选依赖 {0} 需要 {1}（当前 {2}）", "選用相依項目 {0} 需要 {1}（目前 {2}）", "任意依存 {0} は {1} を要求しています（現在 {2}）"},
        {"Optional self-dependency cycle degraded", "可选自依赖循环已降级", "選用自我相依循環已降級", "任意の自己循環依存を縮退しました"},
        {"Optional ordering degraded due to dependency cycle", "存在依赖循环，已降级可选加载顺序", "存在相依循環，已降級選用載入順序", "依存循環により任意依存の読み込み順を縮退しました"},
        {"Web panel assets are unavailable (status {0}).", "Web 面板资源不可用（状态 {0}）。", "Web 面板資源無法使用（狀態 {0}）。", "Web パネルのアセットを利用できません（状態 {0}）。"},
        {"WebView2 panel assets configuration is invalid.", "WebView2 面板资源配置无效。", "WebView2 面板資源設定無效。", "WebView2 パネルのアセット設定が無効です。"},
        {"Web panel assets directory is missing.", "Web 面板资源目录不存在。", "Web 面板資源目錄不存在。", "Web パネルのアセットディレクトリが見つかりません。"},
        {"Web panel entry document is missing.", "Web 面板入口页面不存在。", "Web 面板入口頁面不存在。", "Web パネルのエントリーページが見つかりません。"},
        {"Enable VR plugin (GakuVRify)", "启用 VR 插件（GakuVRify）", "啟用 VR 外掛程式（GakuVRify）", "VR プラグイン（GakuVRify）を有効にする"},
        {"Loaded this session. Restart the game to apply changes.", "本次已加载。修改后请重启游戏。", "本次已載入。變更後請重新啟動遊戲。", "今回は読み込み済みです。変更後はゲームを再起動してください。"},
        {"Not loaded this session. Restart the game to apply changes.", "本次未加载。修改后请重启游戏。", "本次未載入。變更後請重新啟動遊戲。", "今回は未読み込みです。変更後はゲームを再起動してください。"},
        {"Not loaded this session. Will enable on game restart.", "本次未加载。重启游戏后将启用。", "本次未載入。重新啟動遊戲後將啟用。", "今回は未読み込みです。ゲームの再起動後に有効になります。"},
        {"Loaded this session. Will disable on game restart.", "本次已加载。重启游戏后将关闭。", "本次已載入。重新啟動遊戲後將停用。", "今回は読み込み済みです。ゲームの再起動後に無効になります。"},
        {"Load failed this session. Will retry on game restart.", "本次加载失败。重启游戏后将重试。", "本次載入失敗。重新啟動遊戲後將重試。", "今回は読み込みに失敗しました。ゲームの再起動後に再試行します。"},
        {"Load failed this session. Will stay off on game restart.", "本次加载失败。重启游戏后将保持关闭。", "本次載入失敗。重新啟動遊戲後將保持停用。", "今回は読み込みに失敗しました。ゲームの再起動後も無効のままです。"},
        {"Check for updates", "检查更新", "檢查更新", "更新を確認"},
        {"Checking GakuLoader...", "正在检查 GakuLoader…", "正在檢查 GakuLoader…", "GakuLoader を確認中…"},
        {"Check failed. Try again later.", "检查失败，请稍后重试。", "檢查失敗，請稍後重試。", "確認できません。後でもう一度お試しください。"},
        {"Up to date", "已是最新版", "已是最新版", "最新版です"},
        {"Local version is newer. Latest release", "本地版本较新，线上正式版", "本機版本較新，線上正式版", "ローカル版の方が新しいです。最新の正式版"},
        {"Update available", "发现新版本", "發現新版本", "新しいバージョンがあります"}
    };
    static_assert(sizeof(strings) / sizeof(strings[0]) == static_cast<size_t>(Key::CountKeys));
    const uint32_t language = LanguageSettings::Current();
    return strings[static_cast<size_t>(key)][language < 4 ? language : 0];
}
inline std::string Format(Key key, const std::string& arg0 = {}, const std::string& arg1 = {},
                          const std::string& arg2 = {}) {
    std::string out(Text(key));
    const std::string* args[3] = {&arg0, &arg1, &arg2};
    const char* tokens[3] = {"{0}", "{1}", "{2}"};
    for (int i = 0; i < 3; ++i) {
        size_t pos = 0;
        while ((pos = out.find(tokens[i], pos)) != std::string::npos) {
            out.replace(pos, 3, *args[i]);
            pos += args[i]->size();
        }
    }
    return out;
}
inline void SetLocalizedReason(std::string& textOut, LocalizedReason& codeOut, Key key,
                               std::string arg0 = {}, std::string arg1 = {}, std::string arg2 = {}) {
    codeOut.key = static_cast<uint32_t>(key);
    codeOut.arg0 = std::move(arg0);
    codeOut.arg1 = std::move(arg1);
    codeOut.arg2 = std::move(arg2);
    textOut = Format(key, codeOut.arg0, codeOut.arg1, codeOut.arg2);
}
inline std::string ResolveReason(const std::string& fallback, const LocalizedReason& code) {
    if (code.key > 0 && code.key < static_cast<uint32_t>(Key::CountKeys)) {
        return Format(static_cast<Key>(code.key), code.arg0, code.arg1, code.arg2);
    }
    return fallback;
}
inline const char* CurrentLanguageTag() {
    static const char* const tags[] = {"en", "zh-Hans", "zh-Hant", "ja"};
    const uint32_t language = LanguageSettings::Current();
    return tags[language < 4 ? language : 0];
}
inline const std::string& LocalizedSummary(const DesktopPluginPanel& plugin) {
    const char* tag = CurrentLanguageTag();
    for (const auto& entry : plugin.localizedSummaries) {
        if (!entry.second.empty() && _stricmp(entry.first.c_str(), tag) == 0) {
            return entry.second;
        }
    }
    return plugin.summary;
}
}
