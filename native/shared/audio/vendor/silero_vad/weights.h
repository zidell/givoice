#ifndef GIVOICE_SILERO_WEIGHTS_H
#define GIVOICE_SILERO_WEIGHTS_H
/* Silero VAD v6.3 16 kHz weights, PyTorch layouts ([out][in][kernel] / [4*128][128]). */
extern const float gv_silero_conv1_weight[128 * 129 * 3], gv_silero_conv1_bias[128];
extern const float gv_silero_conv2_weight[64 * 128 * 3], gv_silero_conv2_bias[64];
extern const float gv_silero_conv3_weight[64 * 64 * 3], gv_silero_conv3_bias[64];
extern const float gv_silero_conv4_weight[128 * 64 * 3], gv_silero_conv4_bias[128];
extern const float gv_silero_lstm_weight_ih[512 * 128], gv_silero_lstm_weight_hh[512 * 128];
extern const float gv_silero_lstm_bias_ih[512], gv_silero_lstm_bias_hh[512];
extern const float gv_silero_final_conv_weight[128], gv_silero_final_conv_bias[1];
#endif
