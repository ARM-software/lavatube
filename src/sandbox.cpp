#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#ifndef __SANE_USERSPACE_TYPES__
#define __SANE_USERSPACE_TYPES__
#endif

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/landlock.h>
#include <linux/prctl.h>
#include <linux/socket.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <stdbool.h>

#include "sandbox.h"
#include "util.h"

#ifndef LANDLOCK_ACCESS_FS_TRUNCATE
#define LANDLOCK_ACCESS_FS_TRUNCATE (1ULL << 14)
#endif

#ifndef landlock_create_ruleset
static inline int
landlock_create_ruleset(const struct landlock_ruleset_attr *const attr,
			const size_t size, const __u32 flags)
{
	return syscall(__NR_landlock_create_ruleset, attr, size, flags);
}
#endif

#ifndef landlock_add_rule
static inline int landlock_add_rule(const int ruleset_fd,
				    const enum landlock_rule_type rule_type,
				    const void *const rule_attr,
				    const __u32 flags)
{
	return syscall(__NR_landlock_add_rule, ruleset_fd, rule_type, rule_attr, flags);
}
#endif

#ifndef landlock_restrict_self
static inline int landlock_restrict_self(const int ruleset_fd,
					 const __u32 flags)
{
	return syscall(__NR_landlock_restrict_self, ruleset_fd, flags);
}
#endif

void sandbox_level_one()
{
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) ABORT("Failed to restrict root privileges");
}

static int landlock_abi()
{
	int abi = landlock_create_ruleset(NULL, 0, LANDLOCK_CREATE_RULESET_VERSION);
	if (abi < 0)
	{
		if (errno == ENOSYS) ABORT("Landlock sandbox is not supported by the current kernel");
		else if (errno == EOPNOTSUPP) ABORT("Landlock sandbox is currently disabled");
		else ABORT("Landlock sandboxing not supported by your system: %s", strerror(errno));
	}
	return abi;
}

void sandbox_level_two(size_t connect_port_count, const uint16_t* connect_ports)
{
#ifndef LANDLOCK_ACCESS_NET_CONNECT_TCP
	(void)connect_port_count;
	(void)connect_ports;
	ABORT("Sandbox level 2 requires build headers with Landlock TCP support");
#else
	const int abi = landlock_abi();
	if (abi < 4) ABORT("Sandbox level 2 requires Landlock ABI 4 for TCP restrictions (found ABI %d)", abi);
	struct landlock_ruleset_attr ruleset_attr = {};
	// Prohibit things we never need to do:
	ruleset_attr.handled_access_fs = LANDLOCK_ACCESS_FS_EXECUTE | LANDLOCK_ACCESS_FS_MAKE_SOCK | LANDLOCK_ACCESS_FS_MAKE_FIFO | LANDLOCK_ACCESS_FS_MAKE_BLOCK | LANDLOCK_ACCESS_FS_MAKE_CHAR;
	ruleset_attr.handled_access_net = LANDLOCK_ACCESS_NET_BIND_TCP | LANDLOCK_ACCESS_NET_CONNECT_TCP;
	int ruleset_fd = landlock_create_ruleset(&ruleset_attr, sizeof(ruleset_attr), 0);
	if (ruleset_fd < 0) ABORT("Failed to create landlock ruleset: %s", strerror(errno));
	for (size_t index = 0; index < connect_port_count; index++)
	{
		struct landlock_net_port_attr port = {};
		port.allowed_access = LANDLOCK_ACCESS_NET_CONNECT_TCP;
		port.port = connect_ports[index];
		if (landlock_add_rule(ruleset_fd, LANDLOCK_RULE_NET_PORT, &port, 0) != 0)
		{
			ABORT("Failed to add TCP port %u to landlock sandbox ruleset: %s", (unsigned)connect_ports[index], strerror(errno));
		}
	}
	if (landlock_restrict_self(ruleset_fd, 0) != 0) ABORT("Failed to enforce landlock ruleset: %s", strerror(errno));
	close(ruleset_fd);
#endif
}

static void sandbox_except_directory(int ruleset_fd, int directory_fd, uint64_t access_flags)
{
	struct landlock_path_beneath_attr path_beneath = {};
	path_beneath.allowed_access = access_flags;
	path_beneath.parent_fd = directory_fd;
	if (landlock_add_rule(ruleset_fd, LANDLOCK_RULE_PATH_BENEATH, &path_beneath, 0) != 0) ABORT("Failed to add path exception to landlock sandbox ruleset: %s", strerror(errno));
}

static void sandbox_except_path(int ruleset_fd, const char* path, uint64_t access_flags)
{
	const int directory_fd = open(path, O_PATH | O_CLOEXEC);
	if (directory_fd < 0) ABORT("Failed to open sandbox exception path %s: %s", path, strerror(errno));
	sandbox_except_directory(ruleset_fd, directory_fd, access_flags);
	close(directory_fd);
}

void sandbox_level_three(int cache_dir_fd)
{
	const int abi = landlock_abi();
	if (abi < 3) ABORT("Sandbox level 3 requires Landlock ABI 3 for truncation restrictions (found ABI %d)", abi);

	const uint64_t output_access = LANDLOCK_ACCESS_FS_MAKE_DIR | LANDLOCK_ACCESS_FS_MAKE_REG
		| LANDLOCK_ACCESS_FS_REMOVE_DIR | LANDLOCK_ACCESS_FS_REMOVE_FILE
		| LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_TRUNCATE;
	struct landlock_ruleset_attr ruleset_attr = {};
	ruleset_attr.handled_access_fs = output_access | LANDLOCK_ACCESS_FS_MAKE_SYM;
	int ruleset_fd = landlock_create_ruleset(&ruleset_attr, sizeof(ruleset_attr), 0);
	if (ruleset_fd < 0) ABORT("Failed to create landlock ruleset: %s", strerror(errno));

	sandbox_except_path(ruleset_fd, ".", output_access);
	sandbox_except_path(ruleset_fd, "/dev", LANDLOCK_ACCESS_FS_WRITE_FILE);
	if (cache_dir_fd >= 0)
	{
		sandbox_except_directory(ruleset_fd, cache_dir_fd,
			LANDLOCK_ACCESS_FS_MAKE_REG | LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_TRUNCATE);
	}

	if (landlock_restrict_self(ruleset_fd, 0) != 0) ABORT("Failed to enforce landlock ruleset: %s", strerror(errno));

	close(ruleset_fd);
}
