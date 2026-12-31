# How to use Cloudy

This tutorial takes you from the download to watching a friend's screen. The first time takes a few
minutes. After that, it is one or two clicks.

One person **shares** and the other **watches**. In the pictures, Alex shares and Nina watches.

- [Before you start](#before-you-start)
- [Share your screen](#share-your-screen)
- [Watch a friend](#watch-a-friend)
- [Next time](#next-time)
- [Use Tailscale instead](#use-tailscale-instead)
- [If something goes wrong](#if-something-goes-wrong)

## Before you start

You both need a Linux PC and Cloudy. For Windows, there is [a beta](windows.md#installer).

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

### 2. Send the code

Click **Copy code** and send it to your friend. It stays the same every time you share.

### 3. Let your friend in

The first time a friend joins, Cloudy asks you and shows a number. Your friend sees a number too.
Ask them to read it to you, in a call or in person.

<img src="images/tutorial-ask.png" width="345" alt="Cloudy says that Nina wants to watch, with a number and the links Let them in and Decline">

- **It is the same number:** click **Let them in**. They won't have to ask again.
- **It is another number, or you expect nobody:** click **Decline**. Someone else has your code.
  Click **Make a new code**, and send the new one to your friends.

### 4. See who is watching

Friends appear in a list when they join. About three seconds after someone leaves, it says so.

<img src="images/tutorial-viewers.png" width="345" alt="The sharing page, listing Nina as watching">

**Edit** gives someone a nickname that only you see, or removes them. After that, they have to ask again. Up to eight friends can watch at once.

Your friends see everything on that screen, including notifications. Click **Stop sharing** or
close Cloudy to end it.

## Watch a friend

### 1. Paste the code

1. Click **Watch a friend**.
2. Type **your name**, if you want your friend to see one that you chose.
3. Copy the code from your friend's message, then click **Paste**.
4. Click **Add & watch**.

<img src="images/tutorial-watch.png" width="345" alt="The page to watch a friend, with a name typed in and an empty box for the code">

### 2. Read your number

The first time, Cloudy shows you a number. Read it to your friend, so that they know it is you.

<img src="images/tutorial-number.png" width="345" alt="Cloudy showing the number to read to a friend">

### 3. Watch

The video opens in the same window. The picture below shows a game running on another PC.

<img src="images/tutorial-video.png" width="690" alt="A game in the video, with the buttons Full screen and Stop">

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

<img src="images/tutorial-friends.png" width="345" alt="The page to watch a friend, with Alex saved in the list">

**To update Cloudy:** download the new file and replace the old one. Your friends and your code are
kept.

## Use Tailscale instead

If you both already use [Tailscale](https://tailscale.com/download), Cloudy can connect with it.
Click **Settings** on the first page and choose **Connect with Tailscale**.

<img src="images/tutorial-settings.png" width="345" alt="The settings, with your name, two ways to connect, and who can watch without asking">

This changes the code that you send. With Tailscale:

- The first time, click **Add a friend**. On Tailscale's page, open the **⋯** menu of this PC, select
  **Share**, and send that link to your friend. They accept it once.
- **Treat the code like a password.** Cloudy doesn't ask before it lets someone in. Anyone who has the code and can reach
  your PC on Tailscale can watch.

Friends who watch you don't choose anything. Their Cloudy sees from your code how to connect.

## If something goes wrong

| What you see | What to do |
|---|---|
| Nothing happens when you double-click the file | Allow it to run as a program in **Properties**. Cloudy needs Ubuntu 24.04, Debian 12, or newer, and working graphics drivers. |
| "Cloudy needs Tailscale" or "Tailscale is off" | Install or open Tailscale, sign in, and try again. |
| "Looking for your friend…" | Check that your friend is sharing and that both of you are online. If they made a new code, ask for it. |
| "No direct connection yet" | Cloudy only sends video straight between your PCs, never through someone else's server. Some mobile, company and school networks don't allow that. Try another network on one side. |
| "Your friend didn't let you in" | Ask them, then wait 30 seconds and try again. |
| "You need the same version of Cloudy" | Both of you download the newest file. |
| It stays on "Connecting…" with Tailscale | Check that your friend is sharing, that you accepted their PC on Tailscale, and that both PCs have Tailscale on. |
| "That code is incomplete" | Copy the whole code again. It starts with `CLOUDY-`. |
| "You didn't choose a screen" | Click **Share my screen** again, and accept when your desktop asks. |
| "Cloudy is already sharing" | Close the other Cloudy window that is sharing. |
| The video is blurry or stutters | Use a cable or move closer to the Wi-Fi. Everyone gets the same video, so one slow viewer lowers the quality for all. Each viewer needs up to 8 Mbps of the sharer's upload. |
| There is no sound | Both of you need the newest Cloudy. The one who shares needs **Share sound too** ticked, and the one who watches should move the mouse over the video and check **Mute** and the volume. |
| Your friend hears their own voice | You are on a call in your browser. Use the Discord app instead, or untick **Share sound too**. |

Something else? [Open an issue](https://github.com/VitorCesarinoMarchese/cloudy/issues) and say what
you clicked and what you saw. Don't include your code.

More details are in [the app guide](app.md).
