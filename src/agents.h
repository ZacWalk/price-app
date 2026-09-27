/* agents.h - the agents: fixed sides, a random trader, two rules, a Q-table, a DQN and an ensemble of learners. */

#ifndef PA_AGENTS_H
#define PA_AGENTS_H

#include "common.h"
#include "env.h"
#include "features.h"
#include "network.h"

typedef struct pa_tabular_config
{
	double learning_rate;
	double discount;
	double epsilon_start;
	double epsilon_end;
	int64_t epsilon_decay_steps;
	double reward_scale;
} pa_tabular_config;

/* 0.1, 0.99, 1 to 0.05 over 200000 steps, rewards scaled by 10000. */
pa_tabular_config pa_tabular_config_default(void);

/* The most hidden layers a DQN takes. */
#define PA_HIDDEN_MAX 16

typedef struct pa_dqn_config
{
	int32_t hidden[PA_HIDDEN_MAX];
	int32_t hidden_count;
	double learning_rate;
	double lr_decay; /* applied after each training epoch; 1.0 is off */
	double discount;
	double epsilon_start;
	double epsilon_end;
	int64_t epsilon_decay_steps;
	double reward_scale; /* rewards become basis points, so Q is O(1) */
	int32_t replay_capacity;
	int32_t replay_warmup;
	int32_t batch_size;
	int32_t train_every;
	int32_t target_sync;
	double huber_delta; /* error, in scaled reward (bps), past which the loss turns linear */
	/* Q error is larger than the cost of switching, so argmax flips on noise. Requiring the edge to cover the move is
	   the correct decision rule; 0 is off. */
	double switch_margin;
} pa_dqn_config;

/* 64,64 hidden, lr 3e-4 without decay, gamma 0.99, 1 to 0.05 over 200000 steps, replay 200000 warmed by 5000, batch 32
   every 4 steps, target sync 2000, Huber 1, no switch margin. */
pa_dqn_config pa_dqn_config_default(void);

typedef enum pa_agent_kind
{
	PA_AGENT_FIXED,     /* always the same side: the bar every learner has to clear */
	PA_AGENT_RANDOM,    /* trades at a chosen rate without an opinion: the real cost floor to beat */
	PA_AGENT_CROSSOVER, /* trades the fast/slow trend spread with a dead band */
	/* Hand-coded form of the one effect that survived the pattern study: drift is positive above the previous session's
	   high. Exists so the learner has to beat it, not because a fixed rule is the goal. */
	PA_AGENT_BREAKOUT,
	PA_AGENT_QTABLE,  /* small enough that the whole learned policy can be printed and read */
	PA_AGENT_DQN,     /* double DQN with experience replay and a target network */
	PA_AGENT_ENSEMBLE /* votes the greedy actions of several independently seeded learners */
} pa_agent_kind;

typedef struct pa_agent pa_agent;

/* The agent called name - flat, long, short, random, crossover, breakout, qtable or dqn - in *out, from alloc.
   DD_NOT_FOUND for another name; DD_INVALID_ARGUMENT, naming the flag to change, for a configuration that cannot
   train. dqn is read only by dqn and tabular only by qtable; either may be null when name does not read it, and
   DD_INVALID_ARGUMENT refuses a learner whose configuration is null. */
dd_status pa_make_agent(const char* name, const pa_features* features, const pa_dqn_config* dqn,
                        const pa_tabular_config* tabular, uint64_t seed, const dd_allocator* alloc, pa_agent** out,
                        dd_error* err);

/* An ensemble over members, which stay the caller's and must outlive it. */
dd_status pa_make_ensemble(pa_agent* const* members, size_t count, const dd_allocator* alloc, pa_agent** out,
                           dd_error* err);

/* Null is ignored. */
void pa_agent_destroy(pa_agent* a);

pa_agent_kind pa_agent_kind_of(const pa_agent* a);
const char* pa_agent_name(const pa_agent* a);

/* The action for state, state_size wide: the features, then position, unrealised pnl and holding time. */
dd_status pa_agent_act(pa_agent* a, const double* state, int32_t state_size, bool greedy, int32_t* action,
                       dd_error* err);
dd_status pa_agent_observe(pa_agent* a, const double* state, int32_t action, double reward, const double* next,
                           bool done, int32_t state_size, dd_error* err);
void pa_agent_begin_episode(pa_agent* a);
/* Starts a matched evaluation window; random members restart from their seed and this window's first bar. */
void pa_agent_begin_evaluation(pa_agent* a, int32_t first_bar);
dd_status pa_agent_end_epoch(pa_agent* a, dd_error* err);
bool pa_agent_learns(const pa_agent* a);
double pa_agent_exploration(const pa_agent* a);
double pa_agent_recent_loss(const pa_agent* a);

/* A Q-table writes its policy as CSV; a DQN writes its network's checkpoint; the rest write nothing. */
dd_status pa_agent_save(const pa_agent* a, const char* path, dd_error* err);
dd_status pa_dqn_save(const pa_agent* a, const char* path, dd_view_u8 prefix, dd_error* err);
dd_status pa_dqn_load(dd_view_u8 bytes, int32_t width, double margin, const dd_allocator* alloc, pa_agent** out,
                      dd_error* err);

/* A Q-table's states, and those it has visited. */
int32_t pa_agent_state_count(const pa_agent* a);
int32_t pa_agent_visited_states(const pa_agent* a);

/* A DQN's network, or NULL. */
const pa_network* pa_agent_network(const pa_agent* a);

#endif
