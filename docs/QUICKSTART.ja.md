[简体中文](QUICKSTART.md) | [English](QUICKSTART.en.md) | **日本語**

# クイックスタート

GakuLoader は『学園アイドルマスター』（PC DMM版）向けのネイティブプラグインホストです。ゲームルート直下の `version.dll` がシステムバージョン API を転送し、プラグインのライフサイクルを管理します。プラグイン開発者は [プラグイン開発ガイド](PLUGIN_DEVELOPMENT.md) を参照してください。

## インストール

先にゲームを完全終了し、既存のホストファイルをバックアップしてください。ビルド成果物 `build/version.dll` と同階層の `WebView2Loader.dll` を `gakumas.exe` と同じゲームルートディレクトリに配置し、プラグインおよびプラグイン付属の Web UI アセット（GakuMotion に同梱の `GakuMotion.UI/` など）を `GakuLoader/plugins/` に配置します。GakuLoader Manager 本体は引き続き ImGui を使用し、`<pluginId>.web-panel/v1` サービス経由でプラグイン提供のアセットエントリーを読み込んでプラグイン領域に WebView2 を描画します。オフラインホストパッケージの手順は [WebView2 ビルドとパッケージング](webview2-build.md) を参照してください。

```text
<ゲームルートディレクトリ>/
├── gakumas.exe
├── version.dll                    GakuLoader
├── WebView2Loader.dll             WebView2 SDK loader（Evergreen Runtime ではありません）
└── GakuLoader\
    ├── Configs/gakuloader.ini     # ホスト設定（任意）
    ├── Logs/gakuloader.log        # ホストログ
    ├── WebView2\Shared\           # ブラウザ共有ユーザーデータ（実行時に作成）
    └── plugins\
        ├── GakuMotion.dll
        ├── GakuMotion.UI\         # GakuMotion リポジトリで同梱されるオフライン React アセット
        └── GakuLocalify.dll
```

`GakuLoader/Configs/gakuloader.ini`（すべて任意項目）：

```ini
[plugins]
; ファイル名は大文字小文字を区別しません。既定は有効で、明示的に false の場合のみスキップします
SomePlugin.dll=false

[hotkeys]
; 旧形式 <pluginId>.<actionId> と互換。一意に一致する場合のみ有効、空欄で割り当て解除
gakumotion.show-gui=Ctrl+Shift+M

[diagnostics]
; 有効にすると詳細な診断トレースを記録します
trace=false

[host]
; 独立したコンソールウィンドウが必要な場合に有効化
console=false
; Manager は常に ImGui を使用します。webview2 は web panel 対応プラグインの内容領域専用で、imgui はプラグイン Web パネルを無効化します。
; Runtime / loader / UI アセットが不足している場合は警告を出し、Manager 内容領域で ImGui にフォールバックします。
ui=webview2

[webview]
; 既定（省略または auto）でゲーム/システムの GPU アダプターに合わせます。default で WebView2 既定アダプターを使用します
gpu=auto

[log]
; debug | info（既定）| warn | error
level=info

[startup]
; 起動境界でプラグイン準備完了を待つタイムアウト（ミリ秒）。既定：infinite
boundary_wait_ms=infinite

[appearance]
theme=Dark
scale=100
; en / zh-Hans / zh-Hant / ja。省略時は Windows の表示言語を使用
language=ja
```

設定を手動編集した場合はゲーム再起動後に反映されます。Manager 内で即時反映と明記された設定はその場で適用されます。プラグインのホットリロードには対応していません。`[plugins]` は `LoadLibrary` 前に無効化された項目をスキップし、ディスク上のファイルはそのまま残します。値は `true/false`、`yes/no`、`1/0` に対応し、空欄時は既定の有効状態を維持します。`[hotkeys]` は物理キー割り当てです。同じ組み合わせが 2 つのオーナーに割り当てられた場合、双方とも無効化され F1 マネージャー上で競合表示となり、サイレントな二重発動は起きません。`F1` は Loader 予約キーです。旧データは自動移行されません。移行が必要な場合は事前にバックアップを取り、各プラグインの移行手順に従って明示的に対応してください。

初回インストール前に既存の `version.dll` と設定をバックアップしてください。アンインストール時はゲームを終了して Loader の `version.dll` を取り除き、導入前に別のプロキシが存在した場合は元のバックアップを復元してください。プラグインと設定はそのまま残せます。

## Manager 設定

**F1** で開くマネージャーは左から順に 4 つのタブを提供します：

- **Plugin List**：登録済みプラグイン、バージョン、ライフサイクル状態、パネルを表示します。「正在激活」（アクティベート中）はプラグイン有効化後にランタイム準備待ちの状態、「已就绪」（準備完了）はランタイムコールバック完了を示します。準備未了の項目にはスピナーが表示され、「失败」（失敗）はそのまま失敗を意味し自動リトライは行われません。
- **Appearance**：テーマ、UI Scale、言語（`简体中文`／`繁體中文`／`日本語`／`English`）を即時適用・保存します。言語設定は任意サービス経由で対応プラグインへ通知され、未対応プラグインは自身の UI 言語を維持します。対応版 GakuLocalify は連携済みですが、ゲーム内翻訳文とリソースセット選択は独立して管理されます。
- **Hotkeys**：Combo ボックスや変更ボタンからキーの組み合わせを入力または実キー録音でき、割り当て解除やプラグイン既定値への復元にも対応します。変更は即時反映・保存され、`F1` は予約済み、競合項目は再割り当てされるまで発動が一時停止されます。保存項目は ID 内のドットと大文字小文字を区別し、旧 `pluginId.actionId` 項目より優先されます。旧項目が複数アクションに一致する場合は無視してログに記録されます。「デフォルトに戻す」はプラグインが現在宣言している既定値に従い、旧項目を削除しません。INI を手動編集したホットキーは再起動が必要です。書式は [ホットキー設定](../wiki/Configuration.md#hotkeys-段) を参照してください。
- **Settings**：コンソール、診断トレース、および検出されたプラグイン DLL（無効化・拒否された DLL を含む）の有効/無効切り替えを設定します。すべて次回ゲーム起動時に反映されます。Motion インポーターと BurstBridge は補助ライブラリのため、独立プラグインとしては一覧表示されません。

UI Scale やディスプレイ DPI が変化すると、フォントはフレーム外で実ピクセル解像度にて再ラスタライズされます。完全な CJK フォントアトラスの上限は 54px・256 MiB RGBA で、上限超過時は直前の利用可能スケールを維持し警告を表示します。言語サービスはサードパーティプラグインの文言を自動翻訳しません。

## 外観

F1 マネージャーの **Manager → Appearance → Theme** から `Dark`、`Sapphire`、`Paper & Ink`、`Apple Light`、`Apple Dark` を選択できます。
外観とスケールは即時反映され、`gakuloader.ini` の `[appearance]` に保存されます。Apple 系 2 種は `theme=AppleLight` / `theme=AppleDark`、スケールはパーセント表記で `scale=100` のように保存されます。
プラグインはホストの ImGui テーマを共有するため、GakuMotion 側も連動して切り替わります。

Apple 風スキンは [Apple デザインリソース](https://developer.apple.com/cn/design/resources/) と [apple-design skill](https://github.com/emilkowalski/skills/tree/main/skills/apple-design) を参考に、ニュートラルカラーの階層化、ブルーのアクセント、角丸コントロール、明確なホバー/押下フィードバック、DPI に応じた余白を採用しています。
現在は ImGui による単色サーフェス描画であり、背景ぼかしや Liquid Glass 描画はなく、SF Pro / SF Symbols アセットも同梱されません。

## ホスト起動の確認

`GakuLoader/Logs/gakuloader.log` に以下の順序でログが出力されます：

```text
Roots ready: gameRoot=... localRoot=...; native plugin activation starts before the game runtime
Scanning ...\GakuLoader\plugins (GakuLoader ABI v1)
Activated GakuMotion v... (native; runtime callbacks deferred)
Runtime ready on thread=...; dispatching onRuntimeReady (metadata/hooks only)
Frame readers ready; Unity window messages will drive actor-independent work
Successfully hooked CampusActorController::LateUpdate (...)
[DesktopUI] independent Win32/D3D11 control window ready ...
```

Desktop コントロールウィンドウのタイトルは `GakuLoader` で、プラグイン一覧に検出・アクティベート・動作状態が表示されます。フレームポンプは actor から分離されており、`onTick` はタイトルやログインなどキャラクターが存在しない画面でも進み、`onActorTick` は生存している actor がある場合のみ実行されます。初めてキャラクターのいるシーンへ入ると次のログが出ます：

```text
First LateUpdate intercepted on actor ...; actor tick active.
```

DLL の検出、プラグインのアクティベート、フレーム/actor 処理の開始はそれぞれ別のマイルストーンです。UI の視認性や字幕・モーションの正確さは引き続き実機で確認してください。

## トラブルシューティングと終了

| 現象 | 確認事項 |
|---|---|
| `Scanning` が出ない | `version.dll` がゲームルートにあるか、他のプロキシやセキュリティソフトに置き換えられていないか確認 |
| プラグインが `Activated` にならない | DLL が `GakuPlugin_Query` をエクスポートし ABI/サイズが一致しているか確認（拒否理由はログに出力） |
| `diagnostic boundary unavailable` | Unity ログ分離のみに影響し、プラグインは通常動作します。ログ転送の診断中でない限り対処不要です |
| ホットキーが反応しない | `[hotkeys]` が空になっていないか、他プラグインと競合していないか確認（F1 マネージャーに表示） |
| 旧 DLL で `rebuild against GakuPlugin.h` のみ出力される | 削除された GML ABI を使用しているため、現行ヘッダーで再ビルドが必要です |
| 管理ウィンドウを閉じてもゲームが終了しない | 管理ウィンドウの X / Alt+F4 はトレイ格納（トレイ不可時は最小化）です。ゲーム終了はゲーム側の終了操作を行ってください |

通常終了はゲームの終了フローに従います：先に Desktop presentation を停止し、逆順でプラグインの `shutdown` を呼び出したうえで、各プラグインの hook / タスク / ホットキーを回収します。強制終了用のウォッチドッグも備えていますが、強制終了時はプラグインの終了処理が保証されないため、固有データの保存を終了コールバックのみに依存しないでください。

診断境界（`DebugLogHandler.Internal_Log` / `Internal_LogException`）はローカル分離のみを行います。公式シンクへの転送や通信・その他テレメトリの改変は行いません。導入失敗時は `WARN` のみ記録されます。

## ソースビルド

VS 2022 / MSVC v143 または VS 2026 / MSVC v145 の「C++ によるデスクトップ開発」ワークロードと Windows SDK をインストールしてください。
リポジトリルートで以下を実行します：

```powershell
.\build.ps1
.\examples\minimal-plugin\build.ps1
.\examples\minimal-plugin\verify.ps1
.\tools\test-docs.ps1
```

`build.ps1` は `vswhere` で MSBuild を検出し `GakuLoader.vcxproj` をビルドします。インストール済みの v143/v145 ツールセットは自動選択されます。
Release は `build/version.dll`、Debug は `build/debug/version.dll` を出力し、同梱の `WebView2Loader.dll` も同階層へコピーします。いずれもローカルビルド専用で、任意の `-OutputDll` は候補 DLL と loader をコピーするのみで、ゲームディレクトリの自動検出や自動配置は行いません。ソリューション全体のエントリーは `GakuLoader.slnx` です。
オフラインホストパッケージは `.\tools\package-release.ps1`（`version.dll` と `WebView2Loader.dll` のみ同梱）を使用します。GakuMotion のフロントエンドビルドとパッケージングは GakuMotion リポジトリ側で行われ、Loader リポジトリ内の `frontend/` には分離された Manager プロトタイプのみ残されています。詳細は [WebView2 ビルドとパッケージング](webview2-build.md) を参照してください。

最小プラグインの検証には合成ホストを使用し、ゲーム・Loader ビルド・MinGW には依存しません。ホスト全体の完全なテストには追加のクロスコンパイラ用フィクスチャが必要です。
詳細は [ビルドとテスト](../wiki/Building.md) を参照してください。フィクスチャ、WARP、合成ホストによる検証は実機でのゲーム挙動確認の代替にはなりません。

インストール・アップグレード・ロールバックの手順は [インストールとアンインストール](../wiki/Installation.md) を、全章一覧は [Wiki ホーム](../wiki/Home.md) をご覧ください。

[ドキュメント一覧](README.ja.md) · [プロジェクトトップ](../README.ja.md)
