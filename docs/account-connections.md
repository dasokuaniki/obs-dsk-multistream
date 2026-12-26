# DSK Account Connections

DSK keeps account login separate from output start/stop. Editing a target does not replace its saved connection until the edit is saved successfully.

## タイトル・ジャンルの変更

1. OBSのDSK Streamingドックから「タイトル・ジャンルの変更」を開きます。
2. タイトルを変更する場合は100文字以内で入力します。接続は配信先の設定で保存したものを自動で使います。この画面でのログインは不要です。同じサービスに複数のアカウントがあるときは、使うものを選びます。
3. Twitch、Kick、YouTubeから変更先を選択します。複数選択もできます。YouTubeは配信中・予約中の一覧から対象の枠を指定します。日時はPCの現地時刻です。
4. 「ジャンル」でTwitchのゲーム名やカテゴリー名を検索し、候補から選びます。接続済みのKickに同名の候補が1件あれば自動で選びます。Twitchでゲームと確認できた場合は、YouTubeで「ゲーム」を選びます。複数の候補があるときは自分で選んでください。Kickの個別検索とYouTubeの一覧からの選択もできます。手動で選んだ内容は「選択をクリア」するまで優先します。
5. ジャンルだけを変えるときはタイトルを空欄にし、チェックしたすべての変更先でジャンルを選んでください。タイトルだけを変える場合はジャンルを「変更しない」にします。
6. 「変更内容を確認」でタイトル、ジャンル、アカウント名・ID、配信枠を確認し、「変更を反映」を押します。

TwitchとKickは、配信先の設定で接続したアカウントをタイトルとジャンルの変更にも使います。以前のバージョンで接続した配信先にはタイトル変更の権限がないため、配信先の設定で「再接続」を1回押し、保存してください。配信キーを手動で入力した配信先では変更できません。

アカウントを確認できない場合は「接続先を更新」を押してください。確認できるまで、そのサービスへの変更は送信しません。「要再接続」と表示された場合は、配信先の設定で「再接続」を押して保存してから、もう一度更新してください。

複数の接続に問題がある場合は、サービスごとに原因を表示します。一時的に接続を確認できないときは、時間をおいて「接続先を更新」を押してください。認証切れと表示された場合は、該当する配信先の設定で再接続してください。

YouTubeの「プレビュー開始中」「開始中」の枠は一覧に表示されますが、選択できません。開始処理が終わったら「接続先を更新」を押し、YouTubeを選び直してください。

YouTubeで「予約中または配信中の枠はありません」と表示された場合は、選択したチャンネルを確認してください。取得失敗の場合は時間をおいて再試行してください。APIの利用上限に達した場合、タイトル変更画面を開き直しても、YouTubeへの再試行は上限検出から1分間停止します。上限の解除にはさらに時間がかかる場合があります。TwitchとKickは引き続き使用できます。

「変更を反映」を押した後も、最初の送信が始まるまでは「キャンセル」で中止できます。配信枠の一覧取得と、反映時の確認から送信完了までの処理には、それぞれ45秒の制限があります。制限時間を過ぎると残りの送信を中止し、送信済みで応答がないものは、サービス側の現在の内容を読み直して判定します。反映を確認できなければ結果不明と表示します。結果が分からない変更は自動で再送しません。認証切れで拒否された変更だけは、接続を更新して1回送り直します。

複数のYouTube登録がある場合、別の登録先を選択すると、接続と配信枠の選択が切り替わります。

YouTubeの動画情報の版（ETag）を取得できない場合や、取得後に別の編集が入り更新が拒否された場合は、残りの配信先への送信も中止します。接続先を更新して内容を確認してください。

確認中に枠が終了したり、タイトル・公開範囲・配信状態・予約日時の変更を再確認時に検出したりすると、送信前に一括変更を中止します。接続先を更新し、対象を選び直してください。送信後はサービスごとに結果が異なる場合があります。

配信先ごとに結果が出ます。一部だけ失敗した場合はその配信先だけを選び直してください。結果不明の場合は各サービスの管理画面で確認してから再操作してください。この操作で配信は開始されません。公開範囲と配信キーは変わりません。ジャンルを「変更しない」にした配信先では、カテゴリーも変わりません。

## Twitch

`Login with Twitch` uses the DSK publisher OAuth relay at `https://auth.dasoku.org` with the dedicated `multistream-account` application profile. The desktop plugin opens the system browser, uses a loopback callback with PKCE, requests `channel:read:stream_key` and `channel:manage:broadcast` (title and category changes), and retrieves the authorized channel's stream key.

- `Connect` creates a connection for a target that has no saved account.
- The button reads `Reconnect` when a Twitch or Kick connection lacks title permission. The previous connection stays until the new login succeeds and `Save` is pressed.
- The same button changes to `Disconnect` after login. Save the disconnected target, reopen it, and press `Connect` to choose another account.
- `Disconnect` clears the account/key in the editor. `Save` commits the removal; `Cancel` keeps the previous saved connection.
- Disconnecting in DSK does not revoke the DSK application's authorization on Twitch. Review or revoke connected applications in the Twitch account's Connections settings, then use DSK Disconnect or complete removal to delete the local key.
- The relay is needed for login and when the title window renews a saved Twitch or Kick connection. RTMP streaming uses the stream key stored in Windows Credential Manager.

Legacy Twitch Client ID and Client Secret fields, and refresh tokens issued to them, are removed when publisher-managed Twitch targets are loaded or saved. They are not needed by distributed clients.

## YouTube

Distribution builds use the verified DSK publisher Google desktop OAuth application by default. A user selects `Login with YouTube` and presses `Connect`; no Google developer Client ID or Client Secret is entered on that machine. OAuth is direct between the desktop plugin and Google with PKCE and a loopback callback.

- The bundled DSK application has a published consent screen and completed Google's verification for its requested YouTube Live scope.
- Google treats installed applications as unable to keep a client secret confidential. The bundled desktop credential identifies the publisher app; user authorization remains protected by PKCE and the local callback.
- DSK stores the user's refresh token in Windows Credential Manager. Bundled publisher credentials are not copied into target settings or the settings JSON.
- `Use custom Google OAuth app` preserves the legacy path for advanced users and existing targets. Custom Client IDs and Client Secrets continue to be stored through the target's DSK credential references.
### Preparing a broadcast

Select the output direction and streams, then choose **Prepare a reservation**.
Check the title, visibility and scheduled time before confirming. New reservations
default to private. In dual mode both servers must support YouTube RTMPS and
Auto-start stays off. When Auto-start is off, DSK requests a pre-live
monitor with zero added delay for new reservations. This does not change
existing reservations or make the broadcast live.

A partial stream-list refresh keeps your previous choices.
If a complete refresh no longer lists the vertical stream you just selected,
choose the vertical stream again before saving or preparing the reservation.
Save the destination before sending if you changed the streams.
Before creation, DSK checks both upcoming and active events, then verifies
that each selected input has exactly one idle status. Use different keys if
another event is still live, even if its encoder is temporarily disconnected.

For horizontal starts that use the YouTube API, DSK checks the prepared video
ID, horizontal stream and visibility again before sending. If you prepared
the event with Auto-start off, it must still be off. If a different reservation
is found during preparation or recovery, DSK asks you to select the broadcast
before starting. Check the title, time, visibility and Auto-start. The picker
flags a different stream key without displaying the key. If the visibility,
stream or Auto-start setting changes during selection, DSK stops before
sending video. After connecting, DSK rechecks the selected broadcast before
requesting a live transition. If the settings no longer match, DSK stops
that output and discards its delayed frames. The same protection applies
if another event starts using the key or a final lookup fails. Check Studio before retrying.
This cannot recall video already sent or prevent YouTube's own Auto-start.

Before starting an API-managed horizontal output, DSK also checks other
broadcasts on the selected key. If another broadcast is live or starting,
use a different key, even if Auto-start is off. If another upcoming broadcast
has Auto-start on, disable it in Studio or use a different key. If DSK cannot
verify the other broadcast's status or Auto-start setting, check Studio and
retry. DSK does not send video while this check is unresolved.

If creation was interrupted, check the result with **Prepare a reservation**
on the original destination using the original horizontal key. Another
destination using the same stream cannot confirm a guessed video ID.
Checking a known reservation in Studio from that destination leaves the
original destination's pending recovery intact. Return to the original
destination and use **Prepare a reservation** to verify the same video ID.
For a destination deleted or never saved in this OBS profile, review the interrupted
operation in Studio from a destination using the same stream. Confirming
the review clears the shared hold without authorizing a start. For another
profile or a record without profile information, return to the original
profile and destination to finish recovery.
If the old horizontal key was retired, select a replacement and check the original
channel and its reservations in Studio. Only confirm retirement if the old
key is gone. This clears the local hold for the reviewed operation and leaves
YouTube broadcasts intact. Prepare the next reservation or select an event
explicitly before starting.

Opening Studio or closing the confirmation keeps the start check in place
across restarts. A newly confirmed reservation replaces the previous start
choice for that destination.

If several broadcasts are listed, DSK asks you to choose even when you
prepared one of them in Multistream or [DSK Comment Viewer](comment-viewer-integration.md).
A single matching Multistream reservation can proceed directly. A single
private Viewer event on the saved stream can also proceed if an older
reservation is unavailable. A different key, an unconfirmed audience or
an outstanding review requires your confirmation. Canceling the picker
leaves the earlier reservation intact. Disabled rows explain why sending is blocked.
If another event uses the same key with Auto-start enabled, turn off Auto-start
on that other event or assign separate keys, then retry. Paired outputs check
both inputs before sending and again when either output connects or reconnects.
If the approved binding changes, a conflict appears or verification fails after
retries, DSK stops both outputs. Confirm the secondary input in Studio.

If no upcoming or active event
exists and there is no pending selection, DSK can reuse a completed broadcast
only when it was private and used the same saved stream. To create an event with
different settings, use **Prepare a reservation**.

### 作成済みのYouTube配信枠を使う

アーカイブ切替など、MultistreamがYouTube APIで開始する場合は、作成済みの枠を使うために「予約枠を準備」を押し直す必要はありません。配信先の編集画面にはキー名が表示され、配信枠は開始時に確認します。

- 開始できない枠を含めて複数の枠があれば「YouTube配信枠を選択」でタイトル、開始予定日時、公開範囲を確認して選びます。
- 選べない枠には理由が表示されます。同じキーを使う別の枠で自動スタートがオンの場合は、その枠の自動スタートをオフにするかキーを分け、もう一度開始してください。
- 横＋縦では送信前に登録済みの横キーとの一致と、縦キーを使う別の枠との競合を確認します。縦キーの割り当てはStudioで確認してください。横・縦どちらの接続時にも再確認し、再接続後も競合や設定変更を検出した場合、または再試行後も確認できない場合は両方の送信を停止します。
- 縦のみでは、登録した縦キーを直接割り当てた枠と、ペアの横キーを割り当てた枠を選べます。後者はStudioで縦キーの割り当ても確認してください。
- コメントビューアーが渡した枠が候補の中で唯一の1件で、登録済みの配信キーと一致し、非公開で安全確認も通れば、選択画面を開かずに送信を開始します。
- それ以外の枠は1件でも確認画面が開き、タイトルや公開範囲などを確認できます。選択をキャンセルしても元の予約は残ります。横＋縦の配信は引き続きStudioで両方の映像を確認してください。

「予約枠を準備」では、JPEGまたはPNG（2 MiB以下）のサムネイルを任意で選べます。新規枠を作成した後に画像を設定します。画像の反映を確認できない場合は、結果画面から画像だけ再試行できます。一致する既存枠が表示された場合は、「サムネイルを差し替える」を選んで保存したときだけ変更されます。配信開始時の枠選択画面では、YouTubeから取得できた画像を確認できます。

### YouTubeをOBS標準の配信先にする

1. OBSの「設定 → 配信」で「カスタム」を選び、YouTubeのRTMPSサーバーと横キーを設定します。OBS側の配信遅延はオフにします。
2. Multistreamで同じ横キーを持つYouTubeログイン登録を1件有効にし、通常配信、横の映像元「OBSメイン」、共有エンコーダーを設定します。
3. MultistreamのOBS標準行または「一括開始」を押し、確認画面が出た場合は、枠のタイトル・公開範囲・自動スタートを確認します。開始前の確認が通ると、OBS標準から横を送信します。「一括開始」で選んだ他サービスはOBSの開始後に続きます。
4. 横＋縦では、事前にStudioで縦キーを割り当てます。OBS標準の横送信開始後にMultistreamが縦を別出力で開始します。

この条件に合わない場合は、枠を確認せずにOBS標準と他の配信先をそのまま開始します。OBS標準と同じキーの登録は、二重送信を防ぐため開始しません。

この連携の対象は手動キーを設定したカスタムRTMPSと通常配信です。OBS側でYouTubeアカウントにログインする方式や、Multistreamによるアーカイブ自動分割には、従来の開始方法を使ってください。

<a id="obs-main-ja"></a>

### 横配信のエンコーダーを共有する

**個別に開始する場合は、必ずOBS標準の配信を先に開始してください。** OBSが「配信中」になってから、YouTube横、Kick、カスタム配信などを好きな順で開始できます。

1. 横の各配信先で映像元を「OBSメイン」にし、「条件が合えば映像エンコーダーを共有」をオンにします。YouTubeの横＋縦では、横の映像元だけを変更します。
2. OBS標準と各配信先で、H.264、CBR、解像度、ビットレート、キーフレーム間隔をそろえます。エンコーダーを指定する場合は同じものを選びます。
3. OBS標準から順に開始します。OBSの配信遅延がオフで、OBS標準と対象の配信先をまとめて開始する場合は「一括開始」でも共有できます。

DSKから先に開始した配信は、後からOBS標準を開始しても自動で共有に切り替わりません。次の配信では上記の順番で開始してください。OBS標準の配信を開始すると、その配信先にも映像が送られます。DSKだけに送信したい場合は、DSKだけを開始してください。

横の設定が一致すれば、OBS標準を含めて横映像のエンコードは1本です。縦映像や「DSK横型」の専用シーンは別にエンコードします。音声もOBS標準とは別です。

### Sharing the OBS streaming encoder

For one horizontal encode, select **OBS Main** for every horizontal destination
and enable encoder sharing. In a paired YouTube destination, choose **OBS Main**
under **Horizontal video source** only if you intend to send the OBS program
instead of your separate horizontal scene. Vertical video stays independent.

Start OBS first or use **Start All**. When starting OBS together with DSK,
eligible destinations wait for the OBS start event. With stream delay enabled,
simultaneous starts use DSK encoding to avoid applying the delay twice.
Start OBS first to share in that case. If OBS fails or times out,
check the affected cards and start them individually. A compatible single
H.264 stream must match the output resolution, CBR bitrate, keyframe interval,
and any explicitly chosen encoder. DSK encodes audio separately. A standalone
start, incompatible stream, or separate scene uses DSK encoding. Starting OBS
later does not switch an already running destination.

### Two encoders on one YouTube event

In a YouTube login destination, choose **Horizontal only**, **Vertical only**, or
**Horizontal + vertical (separate scenes)** under output direction. The original
**OBS Main** choice is still available. In dual mode select two distinct RTMPS
streams from the same login. The existing DSK Horizontal and DSK Vertical docks
supply their respective scenes and each output uses its own video encoding.

Before sending, open the event in YouTube Studio, set its vertical preview to
**Encoder**, and assign the same horizontal and vertical keys to that event. DSK
cannot validate Studio's secondary key assignment through the public YouTube API.
Use DSK to start and stop both outputs from the same card. Start the broadcast in
Studio after verifying both previews. Switching a paired destination to **Vertical
only** or **Horizontal only** sends only the corresponding saved stream and still
uses Studio to start the broadcast. Archive splitting is unavailable when sending
to these paired inputs.

For single-output archive splitting, DSK checks the current event before creating
the next part. It checks both events again before closing the current part. If
creation is uncertain or the events disagree, automatic splitting pauses.
Check both events in Studio before creating another one. DSK leaves any
unconfirmed event in place for review. If OBS closes during the switch, select the
verified next part when restarting the destination. DSK checks that the previous
part is complete and that the next part still has the same stream and visibility
before resuming the switch. The next part inherits the previous part’s visibility
and uses the same stream. DSK keeps YouTube Auto-start off on the next part so it
can switch only after verifying completion of the previous part. If OBS closed
before the next part was bound, assign
the same stream in Studio and select that part on restart.

Before DSK starts YouTube OAuth, the editor displays the DSK privacy policy,
YouTube Terms of Service, Google Privacy Policy, and Google permissions page.
Google's own OAuth consent screen requests the actual account authorization. Disconnecting YouTube
removes the saved account and refresh token after `Save`. The RTMP stream key
remains saved on disconnect. On interactive reconnection, choose the stream
again or re-enter a manual key if DSK cannot verify the old key against the
new account's streams. Cancelling the editor keeps the previous saved connection. Access can also be revoked from
<https://security.google.com/settings/security/permissions>; revoking at Google
does not replace removal of the local credential.

## Kick

`Login with Kick` uses the DSK publisher OAuth relay and a dedicated `multistream-account` application profile. The desktop plugin opens the system browser, uses a loopback callback with PKCE, and requests `user:read`, `channel:read`, `streamkey:read`, and `channel:write` (title and category changes).

The Kick developer application must enable all three matching permissions:
user information, channel information, and stream-key access. Kick can accept
the authorization request while omitting a permission that is disabled on the
developer application. In that case the relay rejects the incomplete token and
the plugin cannot retrieve the stream URL or key. After changing the developer
application permissions, reconnect Kick in the target editor to issue a new
grant.

Comment Viewer and Multistream use different Twitch and Kick provider applications. Multistream must never fall back to the Comment Viewer client registration, and a connection created before this separation may require one reconnect.

After authorization, DSK reads the authenticated channel from Kick's official `GET /public/v1/channels` endpoint and stores the returned RTMP(S) URL and stream key locally. The refresh token is stored in Windows Credential Manager for title and category changes. The access token is kept in memory only. The Comment Viewer keeps its separate Kick profile and does not receive the stream-key permission.

Existing manual Kick targets remain supported. Reconnecting replaces the saved URL and key only after the new login completes successfully and the target is saved.

Kick Partner Program members must enable Kick's Multistreaming toggle when
simulcasting and should review the current Partner Program payout conditions.
See [simulcast guidelines](simulcast-guidelines.md).

## Secret Storage

The settings JSON stores only DSK credential references. User stream keys, refresh tokens, and custom OAuth secrets are written to the current Windows user's Credential Manager under the `DSK Multistream/` namespace. Publisher OAuth values generated into a distribution build are not written into individual target settings.

Run the read-only first-run diagnostic without opening or modifying OBS:

```powershell
powershell.exe -ExecutionPolicy Bypass -File scripts\diagnose-first-run.ps1 -OutputPath build\dsk-first-run-diagnostic.json
```

The report includes file hashes, signatures, duplicate plugin locations, the signed OBS libcurl runtime, settings parse results, credential-reference counts, recent DSK Code Integrity events, and publisher-relay readiness. It does not include stream keys, OAuth tokens, Client Secrets, or credential values.

Normal uninstall preserves these settings and credentials. The uninstaller's
explicit complete-removal option, or the installed
`tools\remove-user-data.ps1` helper, removes only the current Windows user's DSK
Multistream settings and `DSK Multistream/` credentials.
