# FluxVita changelog

Reconstructed from the project's release notes and READMEs. Early entries are
grouped by what each release added; fixes are listed where they were recorded.

## 2.4 - Your own status
- Status menu (SQUARE, or tap the chip next to "+ Join a server"): Online, Idle,
  Do not disturb, Invisible.
- Set or clear a status text (up to 128 characters).
- Saved to your account and sent to the open connection, so other devices see it.
- Your current status and text are read from the server when you connect.

## 2.3 - Online status fix
- Reads the status list Fluxer sends at connect, so friends and direct message
  contacts show dots from the start.
- Asks Fluxer for the status of everyone in the open channel, and asks again as
  new people appear, so community members get dots too.

## 2.2 - Server notices
- Join notices and other system messages show as proper notices
  ("Welcome in, Matty!" with the time) instead of "[unsupported message]".

## 2.1 - Invites
- A server invite link in a message can be opened from the message picker.
- You can also paste an invite link or code (TRIANGLE, or "+ Join a server").
- An invite card shows the server, member and online counts, and Join/Cancel.
- Clear messages for dead, full, banned or restricted invites.

## 2.0 - Editing, typing and status
- Edit your own messages; edited messages are marked.
- Typing indicators, shown and sent.
- Online / idle / do not disturb / offline dots on avatars and in the DM list.

## 1.9 - Pictures and deleting
- Full-screen picture viewer, with Save to the Vita's picture folder.
- Delete your own messages, or others' where you have Manage Messages.
- Confirmation card before deleting.

## 1.8 - Discord-style look
- New layout modelled on Fluxer/Discord: community rail, channel list, rounded
  message rows, avatars, unread badges and a heading bar.

## 1.7 - Replies and touch
- Reply to a message, with or without pinging the author; replies show the
  quoted line.
- Touch screen support: tap, drag and scroll.

## 1.6 - Permissions
- Channels you can't post in are marked read-only (or timed out).
- File sending is hidden where attachments aren't allowed.

## 1.5 - Older messages
- Scroll up to load earlier messages, 40 at a time, holding up to 400.
- Reconnecting or pressing SQUARE returns to the newest 40.
- First release confirmed working on real hardware with this feature set.

## 1.4 - Timestamps
- Message times shown in your Vita's time zone and date/time format.

## 1.3 - Sending files
- Send pictures and videos from the Vita, or take a new photo with either camera.
- Fixed a race in the upload code.

## 1.2.1 - Fix
- Fixed a crash in the picture decoder (libpng) from 1.2.

## 1.2 - Pictures
- Avatars, community icons and a small preview of the first image in a message.
- Spoiler and explicit-flagged images are left out.

## 1.1.1 - Read state
- Syncs read state with your other devices and respects muted channels.
- Mention counts, highlighted mentions and a marker where new messages start.

## 1.0.1 - First working release
- Sign in with a code approved on another device (no password on the Vita).
- Direct messages, communities, categories and text channels.
- Last 40 messages, then new, edited and deleted ones live.
- Send messages with the Vita keyboard.
- Reconnects and resumes after Wi-Fi drops.
