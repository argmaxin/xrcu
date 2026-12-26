CC 				?= clang 
CXX 			?= clang++
LDCONFIG        ?= ldconfig
MKDIR			?= mkdir -p
INSTALL         ?= install
CCLD 			?= mold
LIB_EXT			?= so
STRIP			?= strip
ARCH_FLAG		?= native

OPTFLAGS 	?= -O2 \
			-march=$(ARCH_FLAG)

DIAGFLAGS 	?= -Wall \
			-Wextra \
			-Wpedantic \
			-Wshadow \
			-Wformat=2 \
			-Werror=odr

FEATFLAGS 	?= -fstack-protector-strong \
			-ftree-vectorize \
			-fuse-ld=$(CCLD)

LDFLAGS 	?= -Wl,-O1 \
			-Wl,--as-needed \
			-Wl,-z,pack-relative-relocs \
			-Wl,-z,now,-z,relro \
			-Wl,--no-as-needed \
			-Wl,--as-needed 

CFLAGS 		?= -std=c11 \
			-MMD \
			-MP \
			-pthread \
			$(OPTFLAGS) \
			$(DIAGFLAGS) \
			$(FEATFLAGS) \
			$(BFLAGS)

CXXFLAGS 	?= -std=c++20 \
			$(OPTFLAGS) \
			$(DIAFLAGS) \
			$(FEATFLAGS) \
			$(BFLAGS)

INSTALL_PROGRAM ?= $(INSTALL) -m 0755
INSTALL_DATA    ?= $(INSTALL) -m 0644
INSTALL_PREFIX 	?= /usr
INSTALL_LIBDIR 	?= lib64
INSTALL_INCDIR	?= include
