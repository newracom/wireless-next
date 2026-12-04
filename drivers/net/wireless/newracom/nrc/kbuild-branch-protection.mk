# SPDX-License-Identifier: BSD-3-Clause-Clear
# A kernel built with GCC 8 (Raspberry Pi 5.10) asks every object for
# -msign-return-address=all; GCC 10 and later only warn that the switch is gone
# and sign nothing. Ask for the same protection the way this compiler says it
# (the probe reads the warning's English text, so it runs in the C locale).
# The new switch is probed on its own: cc-option would test it together with
# the kernel's flags, which still carry the old switch, and fail under -Werror.
# Only a kernel whose own flags carry the old switch is touched: a newer one
# asks for -mbranch-protection itself (pac-ret+leaf+bti on a BTI kernel), and
# a module flag added here would come after it and override it.
ifneq ($(KERNELRELEASE),)
ifneq ($(filter -msign-return-address=%,$(KBUILD_CFLAGS)),)
ifneq ($(findstring no longer supported,$(shell LC_ALL=C $(CC) -msign-return-address=all -c -x c /dev/null -o /dev/null 2>&1)),)
    ccflags-remove-y += -msign-return-address=all
ifeq ($(shell LC_ALL=C $(CC) -mbranch-protection=pac-ret+leaf -c -x c /dev/null -o /dev/null >/dev/null 2>&1 && echo y),y)
    ccflags-y += -mbranch-protection=pac-ret+leaf
endif
endif
endif
endif
