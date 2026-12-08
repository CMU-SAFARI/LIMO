#ifndef __TUNING_H__
#define __TUNING_H__

#ifdef __cplusplus
extern "C" {
#endif

void tuning_init(void);  /* reads the config (cmp_init) */
void tuning_cycle(void); /* every cmp_cycle; builds the tuner at the first one */
void tuning_done(void);  /* summary (cmp_done) */

#ifdef __cplusplus
}
#endif

#endif /* #ifndef __TUNING_H__ */
