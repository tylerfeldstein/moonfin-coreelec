# The settings page

[Back to the start](../README.md) · See also: [Settings](settings.md), [Remote, TV and receiver](remote-and-tv.md), [Updating](updating.md)

CoreELEC keeps its settings inside Kodi, and Kodi is off while you use Moonfin. So the box has a small web page instead. You open it on your phone or computer, and it has CoreELEC's own settings plus the few of Moonfin that are not on the TV.

<div align="center">
  <img src="images/settings-phone.gif" width="300" alt="On a phone: signing in, changing a setting of Moonfin, looking at the Bluetooth devices, and the page About.">
</div>

There is nothing to set up. `./moonfin install` puts the page on the box, and it works with any phone, tablet or computer in your home network. You need no other server, no account and no app.

| I want to | Go to |
|---|---|
| Open it for the first time | [Open it](#open-it) |
| Choose or change the password | [The password](#the-password) |
| Know what is where | [What you find there](#what-you-find-there) |
| Do one of the usual things | [Step by step](#step-by-step) |
| Know who can get in | [Who can open it](#who-can-open-it) |
| Put it behind my own web server | [Behind a reverse proxy](#behind-a-reverse-proxy) |
| Do without it | [Turn it off](#turn-it-off) |

## Open it

1. Wake the box. A box that sleeps can't answer.
2. On your phone or computer, in the same network as the box, open its address in the browser. Replace `192.168.1.50` with the address of your box:

   ```text
   http://192.168.1.50
   ```

   `http://coreelec.local` works too on most devices, as long as the box still has the name it came with.

3. Type the password you chose for SSH when you [prepared the box](../README.md#1-prepare-the-box).

You stay signed in on that device for 30 days.

> [!TIP]
> Put it on your phone's home screen, and it is one tap away. On an iPhone: the share button in Safari, then **Add to Home Screen**. On Android: the menu in Chrome, then **Add to Home screen**.

> [!TIP]
> Your router may give the box another address one day. Most routers have a setting for a fixed one, often called "address reservation" or "static DHCP".

## The password

The page takes the box's own password, the one you also use for SSH. You can change it on the page, under **Services**, **SSH Password**.

> [!IMPORTANT]
> If you never chose one, it is `coreelec`, as on every new box. Change it before you do anything else. `./moonfin install` reminds you as long as it is unchanged.

If you turned the SSH password off, or want one for the page alone, choose it from your computer. This asks for the new password and shows nothing while you type:

```bash
./moonfin password
```

Both passwords work from then on. To take the page's own one away again:

```bash
ssh root@192.168.1.50 rm /storage/moonfin/web-password
```

A changed password signs out every device.

## What you find there

<img src="images/settings-moonfin.png" alt="The page on a computer, with the sections on the left and the settings of Moonfin on the right.">

| Section | What is in it |
|---|---|
| **Moonfin** | HDMI-CEC, the name on the TV, how fast a held button repeats, surround sound, the log. Also the buttons that restart Moonfin, restart the box, or put it to sleep |
| **System** | The box's name, time zone, backup and restore, reset, logs that survive a restart |
| **Updates** | CoreELEC versions. Read [Updating](updating.md) before you use it |
| **Network** | Turning Ethernet and Wi-Fi on and off, the box as an access point, time servers, the firewall |
| **Connections** | Wired and Wi-Fi networks, and the address of each: automatic or your own |
| **Bluetooth** | Remotes, headphones and other devices: pair, connect, remove |
| **Services** | File sharing with Samba, SSH, Cron, Bluetooth, and finding the box by its name |
| **Hardware** | What your box offers: wake over the network, power for USB while it sleeps, processor speed, hard disks |
| **About** | Versions, temperature, free space and memory |

<img src="images/settings-phone.png" alt="Four sections on a phone: the menu, Moonfin, Connections and Bluetooth.">

Everything but **Moonfin** and **About** is CoreELEC's own settings program, unchanged. The page only draws it for a browser. When an update of CoreELEC brings a new setting, it shows up here by itself.

> [!NOTE]
> A change is saved as soon as you make it. Settings of Moonfin need a restart of Moonfin, which the page offers. A restart stops what is playing.

### What is left out

| Left out | Why |
|---|---|
| Automatic updates | Moonfin only fits the CoreELEC it was built for. The page never updates anything by itself |
| Kodi's keyboard, its PIN lock and its Bluetooth sound settings | They only do something in Kodi |
| Sending logs to a public web site | Logs can hold addresses and names. **Show Moonfin's log** shows them to you alone |

## Step by step

### Connect to Wi-Fi

1. Open **Connections** and tap your network.
2. Choose **Connect** and type its password.
3. If a cable was plugged in, unplug it once the network says **Connected**.

> [!WARNING]
> The box may get another address on Wi-Fi. If the page stops answering, look up the new one in your router.

### Pair a remote or headphones

1. Put the device in pairing mode. With most remotes you hold two buttons until a light blinks; its manual says which.
2. Open **Bluetooth** and wait. New devices appear by themselves, marked **New**.
3. Tap yours and choose **Trust and Connect**, or **Pair** if it doesn't offer that.

Devices you have already paired are at the top. Tap one for **Connect** or **Disconnect**, or **Delete** to forget it.

### Give the box a fixed address

1. Open **Connections**, tap the network that says **Connected**, and choose **Edit**.
2. Open **IPv4** and change **IP Address Method** to manual.
3. Fill in the address, the mask (usually `255.255.255.0`) and the gateway (your router's address), and tap **Save**.

A wrong address here locks you out of the page. A reservation in the router does the same job without that risk.

### Change what happens with the TV

Open **Moonfin**. **Sleep when the TV turns off** and **Turn the TV on when Moonfin starts** are the two people look for most. What they do in detail is in [Remote, TV and receiver](remote-and-tv.md).

### Make a backup

<img src="images/settings-backup.gif" alt="Making a backup: System, Create System and Kodi Backup, whether to include thumbnails, the folder, and the message that says where it was saved.">

1. Open **System** and choose **Create System and Kodi Backup**.
2. **Exclude** the thumbnails. They are Kodi's and only make the file larger.
3. Choose **Use this folder**.

The page then says where the file is. Copy it to your computer, because it is no help on a box that broke:

```bash
scp 'root@192.168.1.50:/storage/backup/*.tar' .
```

It holds CoreELEC's settings, Kodi's, Moonfin's, and your sign-in to the media server.

> [!WARNING]
> Treat the file like a password. Your sign-ins and your Wi-Fi password are in it.

### Restore a backup

1. Copy the file to `/storage/backup` on the box if it isn't there:

   ```bash
   scp 20261227120000.tar root@192.168.1.50:/storage/backup/
   ```

2. Open **System**, choose **Restore Backup** and pick the file.
3. Let the box restart. CoreELEC puts the files back while it starts.

### Look at the log

Open **Moonfin** and choose **Show Moonfin's log**. It shows the last 300 lines. For more about playback, turn on **Detailed playback log**, try again, and turn it off afterwards.

### Share a folder with your computer

1. Open **Services** and turn on **Enable Samba**.
2. Turn on **Use Samba Password Authentication**, and choose a name and a password.
3. On a Mac, open the Finder and choose **Go**, **Connect to Server**. On Windows, type it in the Explorer's address bar with backslashes, as in `\\192.168.1.50`:

   ```text
   smb://192.168.1.50
   ```

## Who can open it

Anyone in your home network can load the page, and only someone with the password can sign in. Whoever does can change everything on the box, as with SSH.

- Wrong passwords are answered slowly, one guess a second.
- The page has no encryption of its own, like most devices at home. Don't sign in over a network you don't trust.
- **Never open the box's port in your router.** From outside, use your router's VPN, or something like Tailscale or WireGuard.

It costs the box almost nothing. The program starts when somebody opens the page, and ends ten minutes after the last one was closed. It also runs once after the box starts, to set the processor speed and the other hardware settings, which Kodi would do otherwise.

## Behind a reverse proxy

You don't need this. It is for people who already have a web server at home, such as Caddy, nginx or Traefik, and want `https` and a name instead of an address.

Pass everything on to port 80 of the box. With Caddy that is:

```text
box.example.com {
    reverse_proxy 192.168.1.50:80
}
```

The page keeps a request open for up to 20 seconds while it waits for news, so don't set a shorter time limit.

If the proxy signs people in by itself, it can send the page's password along, and nobody has to type it. The page takes HTTP Basic with the name `root` and either password. The button **Sign out** is hidden then, because the proxy does that. Make sure nobody reaches that name without signing in at the proxy first.

## Turn it off

```bash
ssh root@192.168.1.50 systemctl disable --now moonfin-web.socket moonfin-web.service
```

The next `./moonfin install` turns it on again. Everything on the page can also be done [with commands](settings.md) or in Kodi.

## When it doesn't work

| What you see | What to do |
|---|---|
| The browser can't reach the page | The box is asleep or has another address. Wake it, and look in your router. Type `http://` in front; some browsers try `https` by themselves |
| "That is not the password" | It is the box's password and not the one of your media server. Choose one with `./moonfin password` |
| "The settings page did not start" during the install | Another add-on uses port 80. Remove it, or change its port, and install again |
| A section stays empty | Reload the page. If that doesn't help, look at the page's own log |

This is the page's own log:

```bash
ssh root@192.168.1.50 journalctl -u moonfin-web -n 50 --no-pager
```
