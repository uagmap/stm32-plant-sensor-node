/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "cmsis_os.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "sht40.h"
#include "bh1750.h"
#include "oled.h"
#include "i2c_bus.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */
typedef enum
{
	NODE_BOOT = 0,
	NODE_OK,
	NODE_SHT40_ERROR,
	NODE_BH1750_ERROR,
	NODE_SENSOR_ERROR, //more than one sensor
	NODE_LOG_ERROR,
	NODE_HEATER //UI only, never sent by the sensor task: shown on the LED for HEATER_LED_MS after a heater run
} node_status_t;

typedef enum
{
	PAGE_DASHBOARD = 0,
	PAGE_MAINTENANCE
} ui_page_t;

typedef struct
{
	sht40_sample_t 		climate; //last good sht40 sample
	bh1750_sample_t 	light;	//last good bh1750 sample
	node_status_t 		node_status;
	sht40_status_t 		last_sht40_status;
	bh1750_status_t 	last_bh1750_status;
} sensor_msg_t;
/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
#define LED_PIN 5U
#define BUTTON_PIN 13U
#define BUTTON_DEBOUNCE_MS 50U
#define BUTTON_LONG_MS 800U
#define UI_PAGE_COUNT 2U
#define HEATER_LED_MS 600U //6 fast blinks (10 Hz) after a heater run

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
I2C_HandleTypeDef hi2c1;

UART_HandleTypeDef huart2;

/* Definitions for sensorTask */
osThreadId_t sensorTaskHandle;
const osThreadAttr_t sensorTask_attributes = {
  .name = "sensorTask",
  .stack_size = 512 * 4,
  .priority = (osPriority_t) osPriorityNormal,
};
/* Definitions for uiTask */
osThreadId_t uiTaskHandle;
const osThreadAttr_t uiTask_attributes = {
  .name = "uiTask",
  .stack_size = 512 * 4,
  .priority = (osPriority_t) osPriorityNormal,
};
/* Definitions for sensorQueue */
osMessageQueueId_t sensorQueueHandle;
const osMessageQueueAttr_t sensorQueue_attributes = {
  .name = "sensorQueue"
};
/* USER CODE BEGIN PV */
static ui_page_t ui_page = PAGE_DASHBOARD;
static sht40_sample_t sht40_latest_ok = {0};
static bh1750_sample_t bh1750_latest_ok = {0};

static volatile uint8_t btn_press_armed = 0;
static volatile uint8_t btn_long_fired = 0;
static volatile uint32_t btn_press_start_ms = 0;
static volatile uint32_t btn_last_edge_ms = 0;

static volatile bool heater_request = false;

static sensor_msg_t ui_latest = {0}; // NODE_BOOT status with zero readings
/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_USART2_UART_Init(void);
static void MX_I2C1_Init(void);
void StartSensorTask(void *argument);
void StartUiTask(void *argument);

/* USER CODE BEGIN PFP */
/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */
static void register_led_init(void)
{
	//peripheral RCC -> register AHB1ENR OR= mask for GPIOAEN
	RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN;
	(void)RCC->AHB1ENR;

	// MODER has 2 bits per pin:
	    // 00=input, 01=output, 10=alternate function, 11=analog.
	GPIOA->MODER &= ~(3U << (LED_PIN * 2U)); //reset pin 5 mode bits
	GPIOA->MODER |= (1U << (LED_PIN * 2U));	// set pin 5 to output

	// Output type: 0=push-pull, 1=open-drain.
	GPIOA->OTYPER &= ~(1U << LED_PIN);

	// Output speed: 00=low speed.
	GPIOA->OSPEEDR &= ~(3U << (LED_PIN * 2U));

	// Pull-up/pull-down: 00=no pull.
	GPIOA->PUPDR &= ~(3U << (LED_PIN * 2U));

	// Start with LED off.
	GPIOA->BSRR = (1U << (LED_PIN + 16U));
}

/*static void register_led_toggle(void)
{
	GPIOA->ODR ^= (1U << LED_PIN);
}*/

static void register_led_on(void)
{
	GPIOA->BSRR = (1U << (LED_PIN));
}

static void register_led_off(void)
{
	GPIOA->BSRR = (1U << (LED_PIN + 16U));
}

static uint32_t heater_led_start_ms = 0; //HAL tick when the last heater result arrived (UI task only)
static bool heater_led_active = false;   //true for HEATER_LED_MS after that

static void led_status_update(uint32_t now)
{
	node_status_t status = ui_latest.node_status;

	if (heater_led_active)
	{
		if ((now - heater_led_start_ms) < HEATER_LED_MS)
			status = NODE_HEATER; //shown instead of the real status; ui_latest itself is untouched
		else
			heater_led_active = false;
	}

	switch(status)
	{
	case NODE_BOOT:
		register_led_on();
		break;

	case NODE_OK:
	{
		//1Hz blinking
		if ((now % 1000U) < 500U)
			register_led_on();
		else
			register_led_off();
		break;
	}

	case NODE_SHT40_ERROR:
	{
		//double blink
		uint32_t phase = now % 3000U;
		if (phase < 200U || (phase >= 400U && phase < 600U))
			register_led_on();
		else
			register_led_off();
		break;
	}

	case NODE_BH1750_ERROR:
	{
		//triple blink
		uint32_t phase = now % 3000U;
		if (phase < 200U 	|| (phase >= 400U && phase < 600U)
							|| (phase >= 800U && phase < 1000U))
			register_led_on();
		else
			register_led_off();
		break;
	}

	case NODE_LOG_ERROR:
	{
		uint32_t phase = now % 1000U;
		if (phase < 100U 	|| (phase >= 200U && phase < 300U)
							|| phase >= 400U)
			register_led_on();
		else
			register_led_off();
		break;
	}

	case NODE_SENSOR_ERROR:
	{
		//5Hz blinking
		if ((now % 200U) < 100U)
			register_led_on();
		else
			register_led_off();
		break;
	}

	case NODE_HEATER:
	{
		//10Hz fast blinking: 50 ms on, 50 ms off, counted from the moment the result arrived
		if (((now - heater_led_start_ms) % 100U) < 50U)
			register_led_on();
		else
			register_led_off();
		break;
	}

	default:
		register_led_off();
		break;
	}
}

static void uart_write(const char *message)
{
	HAL_UART_Transmit(&huart2, (uint8_t*)message, strlen(message), HAL_MAX_DELAY);
}

static void i2c_scan(void)
{
	char line[64];
	uint8_t found = 0;
	uart_write("\r\nI2C Scan Start\r\n");
	for (uint8_t addr = 1; addr < 127; addr++)
	{
		if (HAL_I2C_IsDeviceReady(&hi2c1, (uint8_t)(addr<<1), 1, 10) == HAL_OK)
		{
			snprintf(line, sizeof(line), "Found device at 0x%02X\r\n", addr);
			uart_write(line);
			found++;
		}
	}

	if (found == 0)
	{
		uart_write("No I2C devices were found.\r\n");
	}
	else
	{
		snprintf(line, sizeof(line), "I2C Scan done. Found %u device(s).\r\n", found);
		uart_write(line);
	}
}

static bool button_is_pressed(void)
{
	return (GPIOC->IDR & (1U << BUTTON_PIN)) == 0U;
}

static void dashboard_status(char *dst, size_t n)
{
	switch(ui_latest.node_status)
	{
	case NODE_OK:
		snprintf(dst, n, "OK");
		break;
	case NODE_SHT40_ERROR:
			snprintf(dst, n, "SHT40 %s", sht40_status_str(ui_latest.last_sht40_status));
			break;
	case NODE_BH1750_ERROR:
			snprintf(dst, n, "BH1750 %s", bh1750_status_str(ui_latest.last_bh1750_status));
			break;
	case NODE_SENSOR_ERROR:
			snprintf(dst, n, "MULTI"); //many sensors failure
			break;
	case NODE_LOG_ERROR:
			snprintf(dst, n, "LOG");
			break;
	default:
			snprintf(dst, n, "BOOT");
			break;
	}
}

static void ui_show_page(void)
{
	char line[22];

	oled_clear();

	if (ui_page == PAGE_MAINTENANCE)
	{
		oled_text(0, 0, "MAINT");
		oled_text(0, 16, "HOLD = HEATER"); //row 16 = page 2, leaving page 1 blank under the title
	}
	else
	{
		//two columns: left x = 0, right x = 68. A 2x value of 5 characters is 60 px, so the right one ends at the edge.
		oled_text(0, 0, "TEMP");                              //page 0
		oled_text(68, 0, "RH");
		snprintf(line, sizeof(line), "%.1fC", ui_latest.climate.temp_c);
		oled_text2x(0, 8, line);                              //pages 1 and 2
		snprintf(line, sizeof(line), "%.1f%%", ui_latest.climate.rh_pct);
		oled_text2x(68, 8, line);

		oled_text(0, 24, "LUX");                             //page 3
		oled_text(68, 24, "CO2");
		snprintf(line, sizeof(line), "%.0f", ui_latest.light.lux);
		oled_text2x(0, 32, line);                             //pages 4 and 5
		oled_text2x(68, 32, "--");                            //placeholder until the SCD40 driver

		oled_text(0, 48, "SOIL --");                          //page 6, placeholder until the soil ADC
		dashboard_status(line, sizeof(line));
		oled_text(0, 56, line);                               //page 7
	}

	oled_flush();
}

static void ui_short_press(void)
{
	ui_page = (ui_page_t)(((unsigned)ui_page + 1U) % UI_PAGE_COUNT);
}

static void sensor_send(const sensor_msg_t *msg)
{
	(void)osMessageQueuePut(sensorQueueHandle, msg, 0U, 0U);
}

static void ui_heater_once(sht40_sample_t *sample)
{
	sht40_status_t rch = sht40_read_heater_sample(sample);
	sensor_msg_t msg = {0};

	if (rch == SHT40_OK)
		sht40_latest_ok = *sample;

	msg.climate = sht40_latest_ok;
	msg.light = bh1750_latest_ok; // still need to pass full snapshot so need to feed stale bh1750 here
	msg.last_sht40_status = rch;
	msg.last_bh1750_status = bh1750_latest_ok.status;
	msg.node_status = (rch != SHT40_OK) ? NODE_SHT40_ERROR : NODE_OK;

	sensor_send(&msg);
}

/* Must come after ui_short_press / ui_heater_once (or declare prototypes above). */
static void button_ui_process(uint32_t now)
{
	if (btn_press_armed == 0U)
		return;

	uint32_t held = now - btn_press_start_ms;

	if (button_is_pressed())
	{
		if (btn_long_fired == 0U && held >= BUTTON_LONG_MS)
		{
			btn_long_fired = 1U;
			if (ui_page == PAGE_MAINTENANCE)
				heater_request = true;
		}
		return;
	}

	btn_press_armed = 0U;

	if (btn_long_fired != 0U)
		return;

	if (held < BUTTON_DEBOUNCE_MS)
		return;

	ui_short_press();
}

void sensor_poll(void)
{
	static sht40_sample_t climate = {0};
	static bh1750_sample_t light = {0};


	if (heater_request)
	{
	 heater_request = false;
	 ui_heater_once(&climate);
	}

	sht40_status_t sht40_rc = sht40_read_normal_sample(&climate);
	bh1750_status_t bh1750_rc = bh1750_read_sample(&light);

	if (sht40_rc == SHT40_OK) sht40_latest_ok = climate;
	if (bh1750_rc == BH1750_OK) bh1750_latest_ok = light;

	sensor_msg_t msg;
	msg.climate = sht40_latest_ok;
	msg.light = bh1750_latest_ok;
	msg.last_sht40_status = sht40_rc;
	msg.last_bh1750_status = bh1750_rc;

	if ((sht40_rc != SHT40_OK) && (bh1750_rc != BH1750_OK))
	  msg.node_status = NODE_SENSOR_ERROR;
	else if (sht40_rc != SHT40_OK)
	  msg.node_status = NODE_SHT40_ERROR;
	else if (bh1750_rc != BH1750_OK)
	  msg.node_status = NODE_BH1750_ERROR;
	else
	  msg.node_status = NODE_OK;

	sensor_send(&msg);
}

void ui_poll(void)
{
	static uint32_t last_draw_ms = 0;
	static ui_page_t last_page = PAGE_MAINTENANCE;
	sensor_msg_t msg;

	uint32_t now = HAL_GetTick();

	if (osMessageQueueGet(sensorQueueHandle, &msg, NULL, 0U) == osOK)
	{
		ui_latest = msg;

		if (ui_latest.climate.source == 1U)
		{
			heater_led_start_ms = now;                 //start the NODE_HEATER blinks
			heater_led_active = true;
			char line[48];
			snprintf(line, sizeof(line),
					"[heater] %4.1fC %4.1f%%RH\r\n",
					ui_latest.climate.temp_c,
					ui_latest.climate.rh_pct);
			uart_write(line);
		}
	}

	led_status_update(now);
	button_ui_process(now);

	if (ui_page != last_page || (now - last_draw_ms) >= 1000U)
	{
		last_page = ui_page;
		last_draw_ms = now;
		ui_show_page();
	}
}
/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */

  /* USER CODE END 1 */

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  MX_USART2_UART_Init();
  MX_I2C1_Init();
  /* USER CODE BEGIN 2 */
  register_led_init();
  register_led_on();
  uart_write("\r\nSTM32 plant node boot\r\n");
  i2c_scan();
  ui_latest.node_status = NODE_OK;
  /* USER CODE END 2 */

  /* Init scheduler */
  osKernelInitialize();

  /* USER CODE BEGIN RTOS_MUTEX */
  /* add mutexes, ... */
  i2c_bus_init();
  /* USER CODE END RTOS_MUTEX */

  /* USER CODE BEGIN RTOS_SEMAPHORES */
  /* add semaphores, ... */
  /* USER CODE END RTOS_SEMAPHORES */

  /* USER CODE BEGIN RTOS_TIMERS */
  /* start timers, add new ones, ... */
  /* USER CODE END RTOS_TIMERS */

  /* Create the queue(s) */
  /* creation of sensorQueue */
  sensorQueueHandle = osMessageQueueNew (1, sizeof(sensor_msg_t), &sensorQueue_attributes);

  /* USER CODE BEGIN RTOS_QUEUES */
  /* add queues, ... */
  /* USER CODE END RTOS_QUEUES */

  /* Create the thread(s) */
  /* creation of sensorTask */
  sensorTaskHandle = osThreadNew(StartSensorTask, NULL, &sensorTask_attributes);

  /* creation of uiTask */
  uiTaskHandle = osThreadNew(StartUiTask, NULL, &uiTask_attributes);

  /* USER CODE BEGIN RTOS_THREADS */
  /* add threads, ... */
  /* USER CODE END RTOS_THREADS */

  /* USER CODE BEGIN RTOS_EVENTS */
  /* add events, ... */
  /* USER CODE END RTOS_EVENTS */

  /* Start scheduler */
  osKernelStart();

  /* We should never get here as control is now taken by the scheduler */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
  /* USER CODE END 3 */
  }
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Configure the main internal regulator output voltage
  */
  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSI;
  RCC_OscInitStruct.HSIState = RCC_HSI_ON;
  RCC_OscInitStruct.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSI;
  RCC_OscInitStruct.PLL.PLLM = 16;
  RCC_OscInitStruct.PLL.PLLN = 336;
  RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV4;
  RCC_OscInitStruct.PLL.PLLQ = 4;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV2;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_2) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief I2C1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_I2C1_Init(void)
{

  /* USER CODE BEGIN I2C1_Init 0 */

  /* USER CODE END I2C1_Init 0 */

  /* USER CODE BEGIN I2C1_Init 1 */

  /* USER CODE END I2C1_Init 1 */
  hi2c1.Instance = I2C1;
  hi2c1.Init.ClockSpeed = 100000;
  hi2c1.Init.DutyCycle = I2C_DUTYCYCLE_2;
  hi2c1.Init.OwnAddress1 = 0;
  hi2c1.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT;
  hi2c1.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE;
  hi2c1.Init.OwnAddress2 = 0;
  hi2c1.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE;
  hi2c1.Init.NoStretchMode = I2C_NOSTRETCH_DISABLE;
  if (HAL_I2C_Init(&hi2c1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN I2C1_Init 2 */

  /* USER CODE END I2C1_Init 2 */

}

/**
  * @brief USART2 Initialization Function
  * @param None
  * @retval None
  */
static void MX_USART2_UART_Init(void)
{

  /* USER CODE BEGIN USART2_Init 0 */

  /* USER CODE END USART2_Init 0 */

  /* USER CODE BEGIN USART2_Init 1 */

  /* USER CODE END USART2_Init 1 */
  huart2.Instance = USART2;
  huart2.Init.BaudRate = 115200;
  huart2.Init.WordLength = UART_WORDLENGTH_8B;
  huart2.Init.StopBits = UART_STOPBITS_1;
  huart2.Init.Parity = UART_PARITY_NONE;
  huart2.Init.Mode = UART_MODE_TX_RX;
  huart2.Init.HwFlowCtl = UART_HWCONTROL_NONE;
  huart2.Init.OverSampling = UART_OVERSAMPLING_16;
  if (HAL_UART_Init(&huart2) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN USART2_Init 2 */

  /* USER CODE END USART2_Init 2 */

}

/**
  * @brief GPIO Initialization Function
  * @param None
  * @retval None
  */
static void MX_GPIO_Init(void)
{
  GPIO_InitTypeDef GPIO_InitStruct = {0};
  /* USER CODE BEGIN MX_GPIO_Init_1 */

  /* USER CODE END MX_GPIO_Init_1 */

  /* GPIO Ports Clock Enable */
  __HAL_RCC_GPIOC_CLK_ENABLE();
  __HAL_RCC_GPIOH_CLK_ENABLE();
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(LD2_GPIO_Port, LD2_Pin, GPIO_PIN_RESET);

  /*Configure GPIO pin : PC13 */
  GPIO_InitStruct.Pin = GPIO_PIN_13;
  GPIO_InitStruct.Mode = GPIO_MODE_IT_FALLING;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(GPIOC, &GPIO_InitStruct);

  /*Configure GPIO pin : LD2_Pin */
  GPIO_InitStruct.Pin = LD2_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(LD2_GPIO_Port, &GPIO_InitStruct);

  /* EXTI interrupt init*/
  HAL_NVIC_SetPriority(EXTI15_10_IRQn, 5, 0);
  HAL_NVIC_EnableIRQ(EXTI15_10_IRQn);

  /* USER CODE BEGIN MX_GPIO_Init_2 */

  /* USER CODE END MX_GPIO_Init_2 */
}

/* USER CODE BEGIN 4 */
void HAL_GPIO_EXTI_Callback(uint16_t GPIO_pin)
{
	if(GPIO_pin != GPIO_PIN_13)
		return;
	uint32_t now = HAL_GetTick();
	if ((now - btn_last_edge_ms) < BUTTON_DEBOUNCE_MS)
		return;

	btn_last_edge_ms = now;
	btn_press_start_ms = now;
	btn_press_armed = 1U;
	btn_long_fired = 0U;
}
/* USER CODE END 4 */

/* USER CODE BEGIN Header_StartSensorTask */
/**
  * @brief  Function implementing the sensorTask thread.
  * @param  argument: Not used
  * @retval None
  */
/* USER CODE END Header_StartSensorTask */
void StartSensorTask(void *argument)
{
  /* USER CODE BEGIN 5 */

  uint32_t next = osKernelGetTickCount();
  /* Infinite loop */
  for(;;)
  {
    sensor_poll();
    next += 1000U;
    if (osDelayUntil(next) != osOK) //missed deadline case
      next = osKernelGetTickCount();
  }
  /* USER CODE END 5 */
}

/* USER CODE BEGIN Header_StartUiTask */
/**
* @brief Function implementing the uiTask thread.
* @param argument: Not used
* @retval None
*/
/* USER CODE END Header_StartUiTask */
void StartUiTask(void *argument)
{
  /* USER CODE BEGIN StartUiTask */
  oled_init();
  /* Infinite loop */
  for(;;)
  {
	  ui_poll();
	  osDelay(1);
  }
  /* USER CODE END StartUiTask */
}

/**
  * @brief  Period elapsed callback in non blocking mode
  * @note   This function is called  when TIM11 interrupt took place, inside
  * HAL_TIM_IRQHandler(). It makes a direct call to HAL_IncTick() to increment
  * a global variable "uwTick" used as application time base.
  * @param  htim : TIM handle
  * @retval None
  */
void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)
{
  /* USER CODE BEGIN Callback 0 */

  /* USER CODE END Callback 0 */
  if (htim->Instance == TIM11)
  {
    HAL_IncTick();
  }
  /* USER CODE BEGIN Callback 1 */

  /* USER CODE END Callback 1 */
}

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
