#ifndef PV_TABLES_H
#define PV_TABLES_H
#define PV_SPCH_DATA_SIZE 4742
#define PV_NGN_DATA_SIZE 9230
extern const unsigned char pv_spch_data[PV_SPCH_DATA_SIZE];
extern const unsigned char pv_ngn_data[PV_NGN_DATA_SIZE];

/* The voice database of the original FB_11K8.DLL (pv_voice_data.c). */
typedef struct {
    const unsigned char *inst; unsigned long inst_len;  /* INST #256: period records    */
    const unsigned char *demi; unsigned long demi_len;  /* DEMI #257: phoneme-pair maps */
    const unsigned char *hash; unsigned long hash_len;  /* HASH #259: rule index        */
    const unsigned char *rule; unsigned long rule_len;  /* RULE #260: letter-to-sound   */
    int num_pcm;                                        /* NumPCMresources              */
    const unsigned char *const *pcm;                    /* PCMD #300..: 8-bit PCM       */
    const unsigned long *pcm_len;
} PVVoiceData;
extern const PVVoiceData pv_voice_data;

/* The default exception dictionary, FB_DEFLT.DIC (pv_dict_data.c). */
extern const unsigned char pv_dict_bytes[];
extern const unsigned long pv_dict_size;
#endif
