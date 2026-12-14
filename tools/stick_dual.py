"""UiFlow2 startup hook for a StickS3 with the dual-boot partition layout."""

import machine
from esp32 import Partition
from time import sleep_ms, ticks_diff, ticks_ms


def return_to_custom():
    slots = Partition.find(Partition.TYPE_APP, 16, 'app0')
    if not slots:
        raise OSError('Custom firmware partition not found')
    slots[0].set_boot()
    machine.reset()


def install():
    # Also keep the early-boot shortcut if UiFlow is configured to run a program directly.
    button = machine.Pin(12, machine.Pin.IN, machine.Pin.PULL_UP)
    if button.value() == 0:
        sleep_ms(150)
        if button.value() == 0:
            try:
                return_to_custom()
            except OSError as error:
                print('Custom firmware:', error)

    import asyncio
    from startup.sticks3 import Framework

    if getattr(Framework, '_stick_return_installed', False):
        return
    original_run = Framework.run

    async def watch_button():
        pressed_since = None
        while True:
            if button.value():
                pressed_since = None
            elif pressed_since is None:
                pressed_since = ticks_ms()
            elif ticks_diff(ticks_ms(), pressed_since) >= 1600:
                try:
                    return_to_custom()
                except OSError as error:
                    print('Custom firmware:', error)
                    return
            await asyncio.sleep_ms(50)

    async def run_with_return(framework, *args, **kwargs):
        watcher = asyncio.create_task(watch_button())
        try:
            return await original_run(framework, *args, **kwargs)
        finally:
            watcher.cancel()

    Framework.run = run_with_return
    Framework._stick_return_installed = True
