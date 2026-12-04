# skin2candy
convert your Minecraft skin to a retro/[candy](https://www.curseforge.com/minecraft/texture-packs/candy-textures) style

## how to use
choose a skin and where to save it

## how to build
do on Arch/CachyOS:
```bash
sudo pacman -S --needed base-devel zlib zenity
```
after that:
```bash
gcc skin2candy.c -O2 -o skin2candy -lz
```
and for Windows usage:
```bash
sudo pacman -S --needed mingw-w64-gcc
paru -S mingw-w64-zlib
```
after that:
```bash
x86_64-w64-mingw32-gcc skin2candy.c -O2 -o skin2candy.exe -lz -lcomdlg32
```
