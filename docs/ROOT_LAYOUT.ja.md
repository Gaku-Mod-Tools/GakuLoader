[简体中文](ROOT_LAYOUT.md) | [English](ROOT_LAYOUT.en.md) | **日本語**

# GakuLoader データルートと明示的な移行

プロキシ `version.dll` は `gakumas.exe` と同じディレクトリに配置します。新規インストール時、ホストは `GakuLoader/plugins/` からのみプラグインを検出し、任意設定を `GakuLoader/Configs/gakuloader.ini` から読み込み、ログを `GakuLoader/Logs/gakuloader.log` に出力します。`gakuloader.runtime.localRoot` は `GakuLoader` です。パスサービスはこのルート配下に、各プラグイン専用の `Configs`、`PluginData`、`UserData`、`Logs`、`Cache`、`Temp` カテゴリを派生させます。`tools` もこのルート配下に置かれます。C ABI 自体は変更されていません。

オプションの `<pluginId>.web-panel/v1` Web パネルを公開するプラグイン（GakuMotion など）を使用する場合は、さらに `version.dll` と同じ場所に `WebView2Loader.dll` を配置し、プラグイン側でパッケージされたコンパイル済み Web UI フォルダを `GakuLoader/plugins/` 配下（例：`GakuLoader/plugins/GakuMotion.UI/`）に置く必要があります。GakuLoader Manager 自体は引き続き ImGui を使用します。ブラウザのユーザーデータはプラグインのアセットフォルダ内ではなく、`GakuLoader/WebView2/Shared/` 配下に作成されます。これらのランタイムファイルによってプラグイン検出仕様や既存の C ABI が変わることはありません。詳細は [WebView2 ビルドとパッケージング](webview2-build.md) を参照してください。

ローダーは古い `gakumas-local` データや旧ルート直下の INI を自動的にスキャン、コピー、削除、または移行することはありません。既存環境を移行するには、ゲームを終了して独立したバックアップを作成したうえで、内容を確認した `gakuloader.ini` を新しい `Configs` ディレクトリへ、対象のプラグイン DLL を新しい `plugins` ディレクトリへ明示的にコピーしてください。確認せずに既存ファイルを統合または上書きしないでください。プラグインデータおよび旧 Localify アセットは各プラグインのドキュメントに記載された移行手順に従う必要があります。ホストのルートディレクトリを変更しただけではプラグインのデータは引き継がれず選択もされません。移行後の環境で動作確認が完了するまで、元のデータは保持してください。

`GakuBurstBridge.dll` および `GakuMotion.VmdImporter.Native.dll` は Motion の補助ライブラリであり、ホストプラグインではありません。`plugins` ディレクトリに配置できますが、プラグイン検出対象からは除外され、利用側からのみ読み込まれます。
