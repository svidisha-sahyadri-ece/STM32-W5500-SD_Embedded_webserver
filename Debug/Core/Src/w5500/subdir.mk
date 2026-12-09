################################################################################
# Automatically-generated file. Do not edit!
# Toolchain: GNU Tools for STM32 (14.3.rel1)
################################################################################

# Add inputs and outputs from these tool invocations to the build variables 
C_SRCS += \
../Core/Src/w5500/dhcp.c \
../Core/Src/w5500/socket.c \
../Core/Src/w5500/w5500.c \
../Core/Src/w5500/wizchip_conf.c 

OBJS += \
./Core/Src/w5500/dhcp.o \
./Core/Src/w5500/socket.o \
./Core/Src/w5500/w5500.o \
./Core/Src/w5500/wizchip_conf.o 

C_DEPS += \
./Core/Src/w5500/dhcp.d \
./Core/Src/w5500/socket.d \
./Core/Src/w5500/w5500.d \
./Core/Src/w5500/wizchip_conf.d 


# Each subdirectory must supply rules for building sources it contributes
Core/Src/w5500/%.o Core/Src/w5500/%.su Core/Src/w5500/%.cyclo: ../Core/Src/w5500/%.c Core/Src/w5500/subdir.mk
	$(error unable to generate command line)

clean: clean-Core-2f-Src-2f-w5500

clean-Core-2f-Src-2f-w5500:
	-$(RM) ./Core/Src/w5500/dhcp.cyclo ./Core/Src/w5500/dhcp.d ./Core/Src/w5500/dhcp.o ./Core/Src/w5500/dhcp.su ./Core/Src/w5500/socket.cyclo ./Core/Src/w5500/socket.d ./Core/Src/w5500/socket.o ./Core/Src/w5500/socket.su ./Core/Src/w5500/w5500.cyclo ./Core/Src/w5500/w5500.d ./Core/Src/w5500/w5500.o ./Core/Src/w5500/w5500.su ./Core/Src/w5500/wizchip_conf.cyclo ./Core/Src/w5500/wizchip_conf.d ./Core/Src/w5500/wizchip_conf.o ./Core/Src/w5500/wizchip_conf.su

.PHONY: clean-Core-2f-Src-2f-w5500

