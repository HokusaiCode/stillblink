![stillblink: the game for when everything else has crashed](promo/poster.jpg)

**Dedicated to every soul who has ever raised a middle finger at a TTY in the dead of night.**

Everyone who loves Linux carries the same nightmare somewhere deep down: one perfectly ordinary `apt upgrade`, one `pacman -Syu`, one clumsy edit to a config file, and then a reboot. X11 is dead. Wayland is down. The network is gone. Every fancy module has walked out on strike. All that is left of the world is a pitch-black screen, and in the top left corner, one lonely blinking light.

When you are staring at that bare TTY, too tired even to type `fsck`, your brain has crashed harder than your system, and all you want is to yell "**SCREW YOU!**" at the screen: welcome. Take this game home.

It is a terminal game written in pure C, with zero dependencies. It needs no graphics driver. It needs no sound card. It does not even need you to fix your system first. As long as your CPU is still breathing and your terminal can still spit out characters, it runs.

Stop digging through the logs.

Stop fixing GRUB.

Stop looking for that rescue USB stick. Forget it. It's all bullshit.

As long as you can load an AI, anything can be brought back to life. But before that, play for a while.

May this small, humble, plain-text pleasure light one faint glimmer in your formless dark.

---

![Real gameplay](promo/play.gif)

*Actual gameplay. The box art may have been slightly optimistic.*

## Run it

One file, about 1 MB, nothing to install (x86-64 Linux):

```sh
curl -LO https://github.com/HokusaiCode/stillblink/releases/latest/download/stillblink
chmod +x stillblink
./stillblink
```

No network left? Of course not. Put the file on your rescue stick *now*, while everything still works.

### Build it yourself

You need a C compiler and `make`.

```sh
git clone https://github.com/HokusaiCode/stillblink
cd stillblink
make
./stillblink
```

`sudo make install` puts it in `/usr/local/bin`, so that you can just type `stillblink`. `sudo make uninstall` takes it out again.

## Keys

| Key | |
|---|---|
| `A` `D` or `←` `→` | move |
| `S` or `↓` | one step down |
| `W` `E` or `↑` | turn right |
| `Q` | turn left |
| `F` or `Space` | drop: lines cleared this way pay double |
| `H` | hold |
| `-` `+` | speed, 1 to 10 |
| `P` | pause, and the score board |
| `R` | redraw, for when the kernel prints over your game |
| `Esc` | leave |

## How it goes

- You start with a pile of error messages. Clear them, or build on top of them. That part is realistic.
- The speed never changes by itself. This game is for killing time, not for getting tired.
- Faster pays more, once you have cleared ten lines at the new speed.
- `-difficult 0` to `10` sets how bad the pile is. A line with any piece of an error in it pays 100 × the difficulty.
- You have three cherries. Each time you reach the top, one is spent and the upper half is cleared away.

`stillblink -help` lists the other options.

## Good to know

- It needs at least 62 × 22 characters, and grows with the screen: up to six times the size.
- On a Linux console, if it is allowed to read the screen (usually as root), the text that falls apart at the start is your own. It is only read: nothing is stored or sent.
- The only thing it writes is the score board, in `~/.local/state/stillblink/scores`. On a read-only system it simply does not keep the score.
- It puts your terminal back as it was when it ends, even if it is killed politely or crashes itself.
