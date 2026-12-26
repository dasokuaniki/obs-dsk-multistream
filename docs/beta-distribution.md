# DSK Multistream 0.5.2 public beta guide

DSK Multistream is free and open-source software. This public beta is intended
for evaluation before a stable release. Download it only from
<https://dsk.dasoku.org/download> and compare the published SHA-256 value before
running the installer.

## Release status

- Google OAuth verification is approved for the bundled DSK Multistream desktop
  application and its YouTube Live scope.
- Development candidates are not public release artifacts. Public downloads
  remain withheld until the plugin DLL, generated uninstaller, and installer
  have valid, timestamped Authenticode signatures from the DSK publisher and
  the installation lifecycle has passed release verification.
- Do not disable Microsoft Defender, SmartScreen, Smart App Control, browser
  download protection, or other security software to install a candidate.

## Before installing

- Requires 64-bit OBS Studio 32 or later on Windows 10 version 1809 or later.
- Exit OBS Studio before installing, updating, or uninstalling the plugin.
- Twitch, YouTube, and Kick account connections are optional. Manual RTMP is
  available only when the destination has issued an RTMP/RTMPS URL and stream
  key directly to the user.
- TikTok login is not included in the public product. Do not publish or share a
  private TikTok RTMP URL or stream key.

## Updating and uninstalling

0.5.1 keeps the advanced Vertical/Horizontal controls in bounded, wrapping
scroll areas so opening Transform or OBS Link does not push other docks wider.

0.5.0 adds **Docks > DSK Horizontal**, an independent 1920×1080 canvas. Choose
**DSK Horizontal** in a destination's Edit dialog to use it; **OBS Main** retains
the normal OBS composition. Horizontal and vertical video encoders are separate,
while audio uses the existing OBS mix.

The new settings writer uses schema 2. Before upgrading, keep a separate backup
of each OBS profile's `dsk-multistream.json`. A rollback to 0.4.1 requires restoring
that pre-upgrade file with OBS stopped, not only reinstalling the old DLL. Do not
edit the schema number or canvas identifier to force compatibility.

Run the newer installer to update the existing installation. Windows Settings >
Apps > Installed apps can uninstall DSK Multistream. Normal uninstall removes
the plugin and its installed files while preserving destinations and credentials
for reinstall. Choose complete removal in the uninstaller to remove only DSK
Multistream settings and `DSK Multistream/` Windows Credential Manager entries.
It does not remove DSK Comment Viewer or another DSK product.

## Reporting a beta issue

Send the OBS version, Windows version, the failed action, and relevant OBS log
lines to `support@dasoku.org`. Remove stream keys, OAuth codes, access or refresh
tokens, client secrets, and personal information before sending a log.

---

# DSK Multistream 0.5.2 公開ベータ案内

DSK Multistreamは無料のオープンソースソフトウェアです。この公開ベータは、
安定版公開前の評価を目的としています。インストーラーは
<https://dsk.dasoku.org/download> からのみ取得し、実行前に掲載されている
SHA-256と一致することを確認してください。

## 公開状態

- 同梱するDSK MultistreamデスクトップアプリとYouTube Liveスコープについて、
  Google OAuth verification is approved（GoogleのOAuth確認は承認済み）です。
- 開発候補は一般公開用の成果物ではありません。プラグインDLL、生成される
  アンインストーラー、インストーラーのすべてにDSK発行者の有効なタイムスタンプ付き
  Authenticode署名があり、導入から削除までの検証を通過するまで公開しません。
- インストールのためにMicrosoft Defender、SmartScreen、Smart App Control、
  ブラウザーのダウンロード保護、その他のセキュリティ機能を無効にしないでください。

## インストール前の確認

- 64-bit版OBS Studio 32以降と、Windows 10 version 1809以降が必要です。
- インストール、更新、アンインストールの前にOBS Studioを終了してください。
- Twitch、YouTube、Kickのアカウント接続は任意です。Manual RTMPは、配信先から
  利用者本人へRTMP/RTMPS URLとストリームキーが発行されている場合だけ使えます。
- 公開版にTikTokログインは含みません。個人用のTikTok RTMP URLやストリームキーを
  公開・共有しないでください。

## 更新とアンインストール

0.5.1では縦型・横型の詳細設定を折返し・スクロール可能な領域へ収めました。
TransformやOBS Linkを開いても、他のドックを押し広げないようにしています。

0.5.0では独立した1920×1080キャンバスの「ドック > DSK Horizontal」を追加しました。
配信先のEdit画面で「DSK Horizontal」を選ぶと、この構成を送信します。
「OBS Main」は従来のOBSメイン映像です。横型・縦型の映像エンコーダーは独立し、
音声は既存のOBSミックスを使います。

新しい設定の保存形式はschema 2です。更新前に各OBSプロファイルの
`dsk-multistream.json` を別途バックアップしてください。0.4.1へ戻す場合は、
OBSを停止し、旧DLLと更新前の設定ファイルを両方復元します。
schema番号やキャンバスIDだけを変更して互換性を強制しないでください。

新しいインストーラーを実行すると既存版を更新できます。Windowsの「設定 > アプリ >
インストールされているアプリ」からDSK Multistreamをアンインストールできます。
通常削除では、再インストールに備えて配信先設定と認証情報を保持します。
アンインストーラーで「完全削除」を選ぶと、DSK Multistream自身の設定と
Windows資格情報マネージャー内の `DSK Multistream/` 項目だけを削除します。
DSK Comment Viewerや他のDSK製品は削除しません。

## 不具合の報告

OBSとWindowsのバージョン、失敗した操作、関連するOBSログを
`support@dasoku.org` へ送ってください。送信前に、ストリームキー、OAuthコード、
アクセストークン、更新トークン、Client Secret、個人情報を削除してください。
