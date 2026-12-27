//
//  LoxLegacyDMXExtension.hpp
//
//  Created by Markus Fritze on 03.03.19.
//  Copyright (c) 2019 Markus Fritze. All rights reserved.
//

#ifndef LoxLegacyDMXExtension_hpp
#define LoxLegacyDMXExtension_hpp

#include "LoxLegacyExtension.hpp"

#define DMX_CHANNELS 512

typedef struct __attribute__((__packed__)) {
  uint8_t Type;     // bit 0-2: 0=White, 1=RGB, 2=RGBW, 3=Lumitech; bit 3: Smart actor
  uint8_t Slewrate; // 0..100 %/s, bit 7: gamma (perception correction)
  uint16_t Channel; // 0..511
  uint8_t Data[4];
} DMX_Actor;

class LoxLegacyDMXExtension : public LoxLegacyExtension {
  uint8_t fragData[36];
  uint16_t level[DMX_CHANNELS];  // 8.8 fixed point
  uint16_t target[DMX_CHANNELS]; // 8.8 fixed point
  uint16_t step[DMX_CHANNELS];   // 8.8 fixed point change per 10ms, 0 = jump
  uint8_t gammaMask[DMX_CHANNELS / 8];
  uint8_t frame[1 + DMX_CHANNELS]; // start code + channel slots, sent by DMA

  void set_channel(int channel, uint8_t value, bool gamma, uint16_t stepPer10ms);
  void set_actor(const DMX_Actor &actor, uint32_t fadeMs, bool timedFade);
  static void vDMXTask(void *pvParameters);

  virtual void PacketToExtension(LoxCanMessage &message);
  virtual void FragmentedPacketToExtension(LoxMsgLegacyFragmentedCommand_t fragCommand, const void *fragData, int size);
  virtual void StartRequest();

public:
  LoxLegacyDMXExtension(LoxCANBaseDriver &driver, uint32_t serial);

  virtual void Startup(void);
  virtual void Timer10ms(void);
};

#endif /* LoxLegacyDMXExtension_hpp */
