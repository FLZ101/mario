import os
from pathlib import Path

import mkdisk

GRUB = Path("grub4dos-0.4.6a")
MENU = Path(os.environ.get("MARIO_BOOT_MENU", GRUB / "menu.lst"))
GTK = os.environ.get("MARIO_HD1_GTK") == "1"
KERNEL_EXE = Path(os.environ.get("MARIO_KERNEL_EXE", "../src/kernel/kernel.exe"))
BOOT_BIN = KERNEL_EXE.parent.parent / "boot" / "boot.bin"


def _default_hd1_name(gtk: bool, menu: Path) -> str:
    if gtk:
        return "hd1-gtk"
    explicit = os.environ.get("MARIO_HD1_NAME")
    if explicit:
        return explicit
    if menu.name == "menu.lst.text":
        return "hd1-text"
    if menu.name == "menu.lst.vbe_1920x1080":
        return "hd1-vbe-1080p"
    return "hd1-vbe"


disk = mkdisk.Disk(
    name=_default_hd1_name(GTK, MENU),
    size_mib=400,
    label="dos",
    boot_mbr=GRUB / "grldr.mbr",
    partitions=[
        mkdisk.Partition(
            1,
            100,
            "fat32",
            bootable=True,
            content=(
                (GRUB / "grldr", "/"),
                (MENU, "/menu.lst"),
                (Path("hd1/p1"), "/"),
            ),
        ),
        mkdisk.extended(),
        mkdisk.Partition(5, 100, "ext2", content=((Path("hd1/p5"), "/"),)),
        mkdisk.Partition(6, 50, "ext4", content=((Path("hd1/p6"), "/"),)),
        mkdisk.Partition(
            7,
            100,
            "fat32",
            content=(
                (KERNEL_EXE, "/"),
                (BOOT_BIN, "/"),
                (Path("../rd/rdx-gtk" if GTK else "../rd/rdx"), "/rdx"),
                (Path("hd1/p7"), "/"),
            ),
        ),
    ],
)

if __name__ == "__main__":
    os.chdir(Path(__file__).resolve().parent)
    raise SystemExit(mkdisk.main(disk))
