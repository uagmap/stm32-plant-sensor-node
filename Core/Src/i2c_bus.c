#include "cmsis_os.h"
#include "i2c_bus.h"

static osMutexId_t i2c_mutex;

void i2c_bus_init(void)
{
	i2c_mutex = osMutexNew(NULL);
}

void i2c_bus_lock(void)
{
	osMutexAcquire(i2c_mutex, osWaitForever);
}

void i2c_bus_unlock(void)
{
	osMutexRelease(i2c_mutex);
}
