/* Onoke: plugs in the adapter that each console needs for more than two players. build.sh puts
 * it at the end of the core's libretro file, and onoke_net.c calls it. */
#define ONOKE_PAD(n) RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, n)
#ifdef __cplusplus
extern "C"
#endif
void onoke_plug(unsigned players)
{
#if defined(ONOKE_SNES)
	/* Super Multitap in the second port: players 2 to 5. */
	retro_set_controller_port_device(1, ONOKE_PAD(0));

#elif defined(ONOKE_NES)
	/* NES Four Score. The core knows by itself the Famicom games that had an adapter of their own. */
	unsigned port;
	for (port = 2; port < players && port < 4; port++) retro_set_controller_port_device(port, ONOKE_PAD(1));

#elif defined(ONOKE_MD)
	/* The games of Electronic Arts want its own adapter, the rest Sega's. Some cartridges have two
	 * more ports on them, and then nothing goes on the console's. */
	if (system_hw < SYSTEM_MD || (cart.special & HW_J_CART)) return;
	retro_set_controller_port_device(0, strstr(rominfo.copyright, "T-50 ") ? ONOKE_PAD(4) : ONOKE_PAD(6));
#endif
}
