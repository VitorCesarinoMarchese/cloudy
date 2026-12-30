# How to use Cloudy

This tutorial takes you from the download to watching a friend's screen. The first time takes a few
minutes. After that, it is one or two clicks.

One person **shares** and the other **watches**. In the pictures, Alex shares and Nina watches.

- [Before you start](#before-you-start)
- [Share your screen](#share-your-screen)
- [Watch a friend](#watch-a-friend)
- [Next time](#next-time)
- [If something goes wrong](#if-something-goes-wrong)

## Before you start

You both need a Linux PC, Tailscale, and Cloudy. There is no Windows version to download yet.

### 1. Install Tailscale

Tailscale connects your PCs privately over the internet. Each of you uses your own account.
[Install it](https://tailscale.com/download) and sign in. On Linux, its page gives you two
commands to paste in a terminal. That is the only time you need one.

### 2. Download Cloudy

1. Download **Cloudy-x86_64.AppImage** from the
   [latest release](https://github.com/VitorCesarinoMarchese/cloudy/releases/latest).
2. Right-click the file, open **Properties**, and allow it to run as a program. GNOME calls this
   "Executable as Program", and KDE "Is executable".
3. Double-click the file.

<img src="images/tutorial-home.png" width="345" alt="Cloudy's first page, with the buttons Share my screen and Watch a friend">

## Share your screen

### 1. Choose a screen

Click **Share my screen**. Your desktop asks which screen to share. Choose one and accept.

<img src="images/tutorial-share.png" width="345" alt="Cloudy waiting for a friend, with the buttons Copy code and Stop sharing">

### 2. Let your friend reach your PC

Do this once for each friend. Skip it for your own PCs on the same Tailscale account.

1. Click **Add a friend**. Tailscale's page with your machines opens in your browser.
2. Find this PC, open its **⋯** menu, and select **Share**.
3. Copy the share link and send it to your friend. They open it and accept.

Your friend can now reach this PC, but not your other ones. You can take it back on the same page.

### 3. Send the code

Click **Copy code** and send it to your friend in a private message.

> **Treat the code like a password.** It stays the same every time you share, and anyone who has
> it and can reach your PC on Tailscale can watch. If it gets out, click **Make a new code**. The
> old one stops working for everyone.

### 4. See who is watching

Friends appear in a list when they join. About three seconds after someone leaves, it says so.

<img src="images/tutorial-viewers.png" width="345" alt="The sharing page, listing nina on nina-pc as watching">

**Rename** gives someone a nickname that only you see. Up to eight friends can watch at once.

Your friends see everything on that screen, including notifications. Click **Stop sharing** or
close Cloudy to end it.

## Watch a friend

### 1. Accept your friend's PC

Open the Tailscale link that your friend sent you, and accept it. You do this once.

### 2. Paste the code

1. Click **Watch a friend**.
2. Type **your name**, if you want your friend to see one that you chose.
3. Copy the code from your friend's message, then click **Paste**.
4. Click **Add & watch**.

<img src="images/tutorial-watch.png" width="345" alt="The page to watch a friend, with a name typed in and an empty box for the code">

### 3. Watch

The video opens in the same window. The picture below shows a test pattern in place of a real screen.

<img src="images/tutorial-video.png" width="690" alt="The video, with the buttons Full screen and Stop">

| To | Do this |
|---|---|
| Show the buttons | Move the mouse over the video, or press Tab |
| Switch full screen | Double-click the video, or press F |
| Leave full screen | Press Escape |
| Stop watching | Click **Stop** |

If your friend stops and starts again, the video continues by itself.

## Next time

**To share:** click **Share my screen**. Friends who have your code don't need it again.

**To watch:** click **Watch a friend**, then **Watch** next to their name. **Edit** renames or
removes them.

<img src="images/tutorial-friends.png" width="345" alt="The page to watch a friend, with Alex on alex-pc saved in the list">

**To update Cloudy:** download the new file and replace the old one. Your friends and your code are
kept.

## If something goes wrong

| What you see | What to do |
|---|---|
| Nothing happens when you double-click the file | Allow it to run as a program in **Properties**. Cloudy needs Ubuntu 24.04, Debian 12, or newer, and working graphics drivers. |
| "Cloudy needs Tailscale" or "Tailscale is off" | Install or open Tailscale, sign in, and try again. |
| It stays on "Connecting…" | Check that your friend is sharing, that you accepted their PC on Tailscale, and that both PCs have Tailscale on. If they made a new code, ask for it. |
| "That code is incomplete" | Copy the whole code again. It starts with `CLOUDY-`. |
| "You didn't choose a screen" | Click **Share my screen** again, and accept when your desktop asks. |
| "Cloudy is already sharing" | Close the other Cloudy window that is sharing. |
| The video is blurry or stutters | Use a cable or move closer to the Wi-Fi. Everyone gets the same video, so one slow viewer lowers the quality for all. Each viewer needs up to 8 Mbps of the sharer's upload. |
| There is no sound | Cloudy doesn't send sound yet. Use a voice call next to it. |

Something else? [Open an issue](https://github.com/VitorCesarinoMarchese/cloudy/issues) and say what
you clicked and what you saw. Don't include your code.

More details are in [the app guide](app.md).
