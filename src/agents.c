/* agents.c - the agents. */

#include "agents.h"

#include <stdio.h>

struct pa_agent
{
	pa_agent_kind kind;
	char name[16];
	const dd_allocator* alloc;

	/* fixed */
	int32_t action;

	/* random, qtable and dqn */
	pa_rng rng;
	uint64_t evaluation_seed;
	double flip;
	int32_t held;

	/* crossover and breakout */
	double threshold;
	int32_t column;

	/* qtable */
	pa_tabular_config tabular;
	int32_t feature_columns;
	int32_t trend_column;
	int32_t return_column;
	int32_t volatility_column;
	double* q;
	int32_t* visits;
	int32_t states;

	/* dqn */
	pa_dqn_config dqn;
	int32_t state_size;
	pa_network online;
	pa_network target;
	double* replay_states;
	double* replay_next;
	int32_t* replay_actions;
	double* replay_rewards;
	uint8_t* replay_dones;
	int32_t stored;
	int32_t cursor;
	/* Reused across updates so a training step allocates nothing. */
	double* batch_states;
	double* batch_next;
	double* batch_grad;
	double* batch_target;
	int32_t* batch_index;
	int32_t* batch_pick;

	/* ensemble */
	pa_agent** members;
	size_t member_count;

	int64_t steps;
	double loss;
};

static const double PA_TREND_EDGES[] = {-1.0, -0.3, 0.3, 1.0};
static const double PA_RETURN_EDGES[] = {-1.0, -0.3, 0.3, 1.0};
static const double PA_VOL_EDGES[] = {-0.3, 0.3};

pa_tabular_config pa_tabular_config_default(void)
{
	const pa_tabular_config c = {0.1, 0.99, 1.0, 0.05, 200000, 10000.0};
	return c;
}

pa_dqn_config pa_dqn_config_default(void)
{
	pa_dqn_config c;
	memset(&c, 0, sizeof c);
	c.hidden[0] = 64;
	c.hidden[1] = 64;
	c.hidden_count = 2;
	c.learning_rate = 3e-4;
	c.lr_decay = 1.0;
	c.discount = 0.99;
	c.epsilon_start = 1.0;
	c.epsilon_end = 0.05;
	c.epsilon_decay_steps = 200000;
	c.reward_scale = 10000.0;
	c.replay_capacity = 200000;
	c.replay_warmup = 5000;
	c.batch_size = 32;
	c.train_every = 4;
	c.target_sync = 2000;
	c.huber_delta = 1.0;
	c.switch_margin = 0.0;
	return c;
}

static int32_t pa_bucket(double value, const double* edges, int32_t count)
{
	int32_t index = 0;
	while (index < count && value >= edges[index])
	{
		index += 1;
	}
	return index;
}

static double pa_decayed(double start, double end, int64_t step, int64_t over)
{
	if (over <= 0)
	{
		return end;
	}
	const double t = pa_clamp((double)step / (double)over, 0.0, 1.0);
	return start + (end - start) * t;
}

/* Epsilon is a probability. A decay over zero steps starts at the end rate; a negative one means nothing. */
static bool pa_valid_exploration(double start, double end, int64_t over)
{
	return start >= 0.0 && start <= 1.0 && end >= 0.0 && end <= 1.0 && over >= 0;
}

/* Each check names the flag to change; written so NaN fails too. */
static bool pa_require(bool valid, const char* learner, const char* rule, dd_error* err)
{
	if (!valid)
	{
		char text[sizeof err->text];
		snprintf(text, sizeof text, "invalid %s configuration: %s", learner, rule);
		pa_fail(err, DD_INVALID_ARGUMENT, text);
	}
	return valid;
}

static int32_t pa_held_position(const double* state, int32_t state_size)
{
	return (int32_t)state[state_size - 3];
}

static void* pa_agent_array(pa_agent* a, size_t count, size_t size, bool* ok)
{
	size_t bytes = 0;
	void* p = dd_mul_size(count, size, &bytes) ? dd_alloc(a->alloc, bytes) : NULL;
	if (p == NULL)
	{
		*ok = false;
	}
	else
	{
		memset(p, 0, bytes);
	}
	return p;
}

static void pa_agent_drop(pa_agent* a, void* p, size_t count, size_t size)
{
	if (p != NULL)
	{
		dd_free(a->alloc, p, count * size);
	}
}

void pa_agent_destroy(pa_agent* a)
{
	if (a == NULL)
	{
		return;
	}
	const size_t states = (size_t)a->states;
	pa_agent_drop(a, a->q, states * PA_ACTION_COUNT, sizeof(double));
	pa_agent_drop(a, a->visits, states, sizeof(int32_t));

	const size_t capacity = (size_t)a->dqn.replay_capacity;
	const size_t batch = (size_t)a->dqn.batch_size;
	const size_t width = (size_t)a->state_size;
	pa_network_free(&a->online);
	pa_network_free(&a->target);
	pa_agent_drop(a, a->replay_states, capacity * width, sizeof(double));
	pa_agent_drop(a, a->replay_next, capacity * width, sizeof(double));
	pa_agent_drop(a, a->replay_actions, capacity, sizeof(int32_t));
	pa_agent_drop(a, a->replay_rewards, capacity, sizeof(double));
	pa_agent_drop(a, a->replay_dones, capacity, sizeof(uint8_t));
	pa_agent_drop(a, a->batch_states, batch * width, sizeof(double));
	pa_agent_drop(a, a->batch_next, batch * width, sizeof(double));
	pa_agent_drop(a, a->batch_grad, batch * PA_ACTION_COUNT, sizeof(double));
	pa_agent_drop(a, a->batch_target, batch, sizeof(double));
	pa_agent_drop(a, a->batch_index, batch, sizeof(int32_t));
	pa_agent_drop(a, a->batch_pick, batch, sizeof(int32_t));

	pa_agent_drop(a, a->members, a->member_count, sizeof(pa_agent*));
	dd_free(a->alloc, a, sizeof *a);
}

static pa_agent* pa_agent_new(pa_agent_kind kind, const char* name, const dd_allocator* alloc, dd_error* err)
{
	pa_agent* a = (pa_agent*)dd_alloc(alloc, sizeof(pa_agent));
	if (a == NULL)
	{
		pa_fail(err, DD_NO_MEMORY, "out of memory making an agent");
		return NULL;
	}
	memset(a, 0, sizeof *a);
	a->kind = kind;
	a->alloc = alloc;
	snprintf(a->name, sizeof a->name, "%s", name);
	a->held = 1;
	pa_network_init(&a->online, alloc);
	pa_network_init(&a->target, alloc);
	return a;
}

dd_status pa_dqn_load(dd_view_u8 bytes, int32_t width, double margin, const dd_allocator* alloc, pa_agent** out,
                      dd_error* err)
{
	*out = NULL;
	pa_agent* a = pa_agent_new(PA_AGENT_DQN, "dqn", alloc, err);
	if (a == NULL)
	{
		return DD_NO_MEMORY;
	}
	dd_status st = pa_network_decode(&a->online, bytes, err);
	if (st == DD_OK &&
	    (mlp_input_size(a->online.model) != (size_t)width || mlp_output_size(a->online.model) != PA_ACTION_COUNT))
	{
		st = pa_fail(err, DD_MALFORMED, "DQN checkpoint shape does not match the model contract");
	}
	if (st != DD_OK)
	{
		pa_agent_destroy(a);
		return st;
	}
	a->state_size = width;
	a->dqn.switch_margin = margin;
	*out = a;
	return DD_OK;
}

dd_status pa_dqn_save(const pa_agent* a, const char* path, dd_view_u8 prefix, dd_error* err)
{
	if (a->kind != PA_AGENT_DQN)
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "only DQN supports saving a reusable model");
	}
	return pa_network_save_prefixed(&a->online, path, prefix, err);
}

static dd_status pa_make_qtable(pa_agent* a, const pa_features* features, const pa_tabular_config* config,
                                uint64_t seed, dd_error* err)
{
	a->tabular = *config;
	a->feature_columns = features->columns;
	a->trend_column = pa_features_column(features, "trend_fast", err);
	if (a->trend_column < 0)
	{
		return err->status;
	}
	a->return_column = pa_features_column(features, "ret_60", err);
	if (a->return_column < 0)
	{
		return err->status;
	}
	a->volatility_column = pa_features_column(features, "vol_ratio", err);
	if (a->volatility_column < 0)
	{
		return err->status;
	}
	a->rng = pa_rng_make(seed);

	/* A rate outside (0, 1] or a discount above 1 diverges or freezes the table instead of training it. */
	if (!pa_require(config->learning_rate > 0.0 && config->learning_rate <= 1.0, "Q-table", "--q-lr must be in (0, 1]",
	                err) ||
	    !pa_require(config->discount >= 0.0 && config->discount <= 1.0, "Q-table", "--gamma must be in [0, 1]", err) ||
	    !pa_require(pa_valid_exploration(config->epsilon_start, config->epsilon_end, config->epsilon_decay_steps),
	                "Q-table", "--epsilon-decay must be at least 0", err) ||
	    !pa_require(config->reward_scale > 0.0 && pa_finite(config->reward_scale), "Q-table",
	                "the reward scale must be positive", err))
	{
		return DD_INVALID_ARGUMENT;
	}
	a->states = 5 * 5 * 3 * 3;
	bool ok = true;
	a->q = (double*)pa_agent_array(a, (size_t)a->states * PA_ACTION_COUNT, sizeof(double), &ok);
	a->visits = (int32_t*)pa_agent_array(a, (size_t)a->states, sizeof(int32_t), &ok);
	return ok ? DD_OK : pa_fail(err, DD_NO_MEMORY, "out of memory making the Q-table");
}

static dd_status pa_make_dqn(pa_agent* a, const pa_dqn_config* config, int32_t state_size, uint64_t seed, dd_error* err)
{
	a->dqn = *config;
	a->state_size = state_size;
	a->rng = pa_rng_make(seed);
	if (!pa_require(config->batch_size > 0, "DQN", "--batch must be at least 1", err) ||
	    !pa_require(config->target_sync > 0, "DQN", "--target-sync must be at least 1", err) ||
	    !pa_require(pa_finite(config->learning_rate) && config->learning_rate > 0, "DQN", "--lr must be positive",
	                err) ||
	    !pa_require(pa_finite(config->lr_decay) && config->lr_decay > 0, "DQN", "--lr-decay must be positive", err) ||
	    !pa_require(config->discount >= 0 && config->discount <= 1, "DQN", "--gamma must be in [0, 1]", err) ||
	    !pa_require(pa_valid_exploration(config->epsilon_start, config->epsilon_end, config->epsilon_decay_steps),
	                "DQN", "--epsilon-decay must be at least 0", err) ||
	    !pa_require(config->switch_margin >= 0, "DQN", "--switch-margin must be at least 0", err) ||
	    !pa_require(pa_finite(config->huber_delta) && config->huber_delta > 0, "DQN", "--huber-delta must be positive",
	                err) ||
	    !pa_require(state_size > 0 && config->replay_capacity > 0 && config->replay_warmup > 0 &&
	                    config->replay_warmup <= config->replay_capacity && config->train_every > 0 &&
	                    config->hidden_count >= 0 && config->hidden_count <= PA_HIDDEN_MAX,
	                "DQN", "bad replay settings", err))
	{
		/* The arrays below are sized from these; none was allocated. */
		a->dqn.replay_capacity = 0;
		a->dqn.batch_size = 0;
		return DD_INVALID_ARGUMENT;
	}

	int32_t sizes[PA_HIDDEN_MAX + 2];
	int32_t count = 0;
	sizes[count++] = state_size;
	for (int32_t i = 0; i < config->hidden_count; i += 1)
	{
		sizes[count++] = config->hidden[i];
	}
	sizes[count++] = PA_ACTION_COUNT;

	dd_status st = pa_network_build(&a->online, sizes, (size_t)count, seed, err);
	if (st == DD_OK)
	{
		st = pa_network_build(&a->target, sizes, (size_t)count, seed, err);
	}
	if (st == DD_OK)
	{
		st = pa_network_copy_from(&a->target, &a->online, err);
	}
	if (st == DD_OK)
	{
		st = pa_network_set_learning_rate(&a->online, config->learning_rate, err);
	}
	if (st != DD_OK)
	{
		return st;
	}

	const size_t capacity = (size_t)config->replay_capacity;
	const size_t width = (size_t)state_size;
	const size_t batch = (size_t)config->batch_size;
	bool ok = true;
	a->replay_states = (double*)pa_agent_array(a, capacity * width, sizeof(double), &ok);
	a->replay_next = (double*)pa_agent_array(a, capacity * width, sizeof(double), &ok);
	a->replay_actions = (int32_t*)pa_agent_array(a, capacity, sizeof(int32_t), &ok);
	a->replay_rewards = (double*)pa_agent_array(a, capacity, sizeof(double), &ok);
	a->replay_dones = (uint8_t*)pa_agent_array(a, capacity, sizeof(uint8_t), &ok);
	a->batch_states = (double*)pa_agent_array(a, batch * width, sizeof(double), &ok);
	a->batch_next = (double*)pa_agent_array(a, batch * width, sizeof(double), &ok);
	a->batch_grad = (double*)pa_agent_array(a, batch * PA_ACTION_COUNT, sizeof(double), &ok);
	a->batch_target = (double*)pa_agent_array(a, batch, sizeof(double), &ok);
	a->batch_index = (int32_t*)pa_agent_array(a, batch, sizeof(int32_t), &ok);
	a->batch_pick = (int32_t*)pa_agent_array(a, batch, sizeof(int32_t), &ok);
	return ok ? DD_OK : pa_fail(err, DD_NO_MEMORY, "out of memory making the DQN's replay memory");
}

static dd_status pa_make_rule(pa_agent* a, const pa_features* features, const char* column, double threshold,
                              dd_error* err)
{
	a->threshold = threshold;
	a->column = pa_features_column(features, column, err);
	return a->column < 0 ? err->status : DD_OK;
}

dd_status pa_make_agent(const char* name, const pa_features* features, const pa_dqn_config* dqn,
                        const pa_tabular_config* tabular, uint64_t seed, const dd_allocator* alloc, pa_agent** out,
                        dd_error* err)
{
	*out = NULL;
	static const char* const fixed[] = {"short", "flat", "long"};
	pa_agent_kind kind = PA_AGENT_FIXED;
	int32_t action = -1;
	for (int32_t i = 0; i < PA_ACTION_COUNT; i += 1)
	{
		if (strcmp(name, fixed[i]) == 0)
		{
			action = i;
		}
	}
	if (action < 0)
	{
		if (strcmp(name, "random") == 0)
		{
			kind = PA_AGENT_RANDOM;
		}
		else if (strcmp(name, "crossover") == 0)
		{
			kind = PA_AGENT_CROSSOVER;
		}
		else if (strcmp(name, "breakout") == 0)
		{
			kind = PA_AGENT_BREAKOUT;
		}
		else if (strcmp(name, "qtable") == 0)
		{
			kind = PA_AGENT_QTABLE;
		}
		else if (strcmp(name, "dqn") == 0)
		{
			kind = PA_AGENT_DQN;
		}
		else
		{
			char text[sizeof err->text];
			snprintf(text, sizeof text, "unknown agent: %s", name);
			return pa_fail(err, DD_NOT_FOUND, text);
		}
	}
	if ((kind == PA_AGENT_QTABLE && tabular == NULL) || (kind == PA_AGENT_DQN && dqn == NULL))
	{
		return pa_fail(err, DD_INVALID_ARGUMENT, "a learner needs its configuration");
	}

	pa_agent* a = pa_agent_new(kind, name, alloc, err);
	if (a == NULL)
	{
		return DD_NO_MEMORY;
	}
	dd_status st = DD_OK;
	switch (kind)
	{
	case PA_AGENT_FIXED: a->action = action; break;
	case PA_AGENT_RANDOM:
		a->flip = 0.02;
		a->rng = pa_rng_make(seed);
		a->evaluation_seed = seed;
		break;
	case PA_AGENT_CROSSOVER: st = pa_make_rule(a, features, "trend_fast", 0.5, err); break;
	case PA_AGENT_BREAKOUT: st = pa_make_rule(a, features, "pd_high_dist", 0.0, err); break;
	case PA_AGENT_QTABLE: st = pa_make_qtable(a, features, tabular, seed, err); break;
	case PA_AGENT_DQN: st = pa_make_dqn(a, dqn, features->columns + 3, seed, err); break;
	case PA_AGENT_ENSEMBLE: break;
	}
	if (st != DD_OK)
	{
		pa_agent_destroy(a);
		return st;
	}
	*out = a;
	return DD_OK;
}

void pa_agent_begin_evaluation(pa_agent* a, int32_t first_bar)
{
	if (a->kind == PA_AGENT_RANDOM)
	{
		a->rng = pa_rng_make(a->evaluation_seed + (uint64_t)first_bar);
	}
	else if (a->kind == PA_AGENT_ENSEMBLE)
	{
		for (size_t i = 0; i < a->member_count; i += 1)
		{
			pa_agent_begin_evaluation(a->members[i], first_bar);
		}
	}
	pa_agent_begin_episode(a);
}

dd_status pa_make_ensemble(pa_agent* const* members, size_t count, const dd_allocator* alloc, pa_agent** out,
                           dd_error* err)
{
	*out = NULL;
	pa_agent* a = pa_agent_new(PA_AGENT_ENSEMBLE, "ensemble", alloc, err);
	if (a == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (count != 0)
	{
		bool ok = true;
		a->members = (pa_agent**)pa_agent_array(a, count, sizeof(pa_agent*), &ok);
		if (!ok)
		{
			pa_agent_destroy(a);
			return pa_fail(err, DD_NO_MEMORY, "out of memory making the ensemble");
		}
		memcpy(a->members, members, count * sizeof(pa_agent*));
		a->member_count = count;
	}
	*out = a;
	return DD_OK;
}

pa_agent_kind pa_agent_kind_of(const pa_agent* a)
{
	return a->kind;
}

const char* pa_agent_name(const pa_agent* a)
{
	return a->name;
}

static int32_t pa_argmax(const double* q)
{
	int32_t best = 0;
	for (int32_t i = 1; i < PA_ACTION_COUNT; i += 1)
	{
		if (q[i] > q[best])
		{
			best = i;
		}
	}
	return best;
}

static int32_t pa_discretise(const pa_agent* a, const double* state)
{
	const int32_t trend = pa_bucket(state[a->trend_column], PA_TREND_EDGES, 4);
	const int32_t ret = pa_bucket(state[a->return_column], PA_RETURN_EDGES, 4);
	const int32_t vol = pa_bucket(state[a->volatility_column], PA_VOL_EDGES, 2);
	const int32_t position = (int32_t)state[a->feature_columns] + 1;
	return ((trend * 5 + ret) * 3 + vol) * 3 + position;
}

static int32_t pa_best_action(const pa_agent* a, int32_t index)
{
	return pa_argmax(&a->q[(size_t)index * PA_ACTION_COUNT]);
}

double pa_agent_exploration(const pa_agent* a)
{
	switch (a->kind)
	{
	case PA_AGENT_QTABLE:
		return pa_decayed(a->tabular.epsilon_start, a->tabular.epsilon_end, a->steps, a->tabular.epsilon_decay_steps);
	case PA_AGENT_DQN:
		return pa_decayed(a->dqn.epsilon_start, a->dqn.epsilon_end, a->steps, a->dqn.epsilon_decay_steps);
	case PA_AGENT_FIXED:
	case PA_AGENT_RANDOM:
	case PA_AGENT_CROSSOVER:
	case PA_AGENT_BREAKOUT:
	case PA_AGENT_ENSEMBLE: break;
	}
	return 0.0;
}

double pa_agent_recent_loss(const pa_agent* a)
{
	return a->loss;
}

bool pa_agent_learns(const pa_agent* a)
{
	return a->kind == PA_AGENT_QTABLE || a->kind == PA_AGENT_DQN;
}

static dd_status pa_dqn_act(pa_agent* a, const double* state, int32_t state_size, bool greedy, int32_t* action,
                            dd_error* err)
{
	if (!greedy && pa_rng_uniform(&a->rng) < pa_agent_exploration(a))
	{
		*action = pa_rng_index(&a->rng, PA_ACTION_COUNT);
		return DD_OK;
	}
	const double* q = NULL;
	const dd_status st = pa_network_forward(&a->online, state, (size_t)state_size, &q, err);
	if (st != DD_OK)
	{
		return st;
	}
	const int32_t best = pa_argmax(q);
	*action = best;
	if (a->dqn.switch_margin <= 0.0 || state_size < 3)
	{
		return DD_OK;
	}
	const int32_t held = pa_position_to_action(pa_held_position(state, state_size));
	if (held < 0 || held >= PA_ACTION_COUNT || best == held)
	{
		return DD_OK;
	}
	const double move = fabs((double)(pa_action_to_position(best) - pa_action_to_position(held)));
	*action = q[best] - q[held] < a->dqn.switch_margin * move ? held : best;
	return DD_OK;
}

static dd_status pa_ensemble_act(pa_agent* a, const double* state, int32_t state_size, bool greedy, int32_t* action,
                                 dd_error* err)
{
	int32_t votes[PA_ACTION_COUNT] = {0};
	for (size_t i = 0; i < a->member_count; i += 1)
	{
		int32_t vote = 0;
		const dd_status st = pa_agent_act(a->members[i], state, state_size, greedy, &vote, err);
		if (st != DD_OK)
		{
			return st;
		}
		votes[vote] += 1;
	}
	int32_t best = 0;
	for (int32_t i = 1; i < PA_ACTION_COUNT; i += 1)
	{
		if (votes[i] > votes[best])
		{
			best = i;
		}
	}
	int32_t leaders = 0;
	for (int32_t i = 0; i < PA_ACTION_COUNT; i += 1)
	{
		if (votes[i] == votes[best])
		{
			leaders += 1;
		}
	}
	/* A split vote is not an opinion. Holding is what the members disagreed about, so changing on a tie would
	   manufacture turnover out of noise. */
	*action = leaders > 1 ? pa_position_to_action(pa_held_position(state, state_size)) : best;
	return DD_OK;
}

dd_status pa_agent_act(pa_agent* a, const double* state, int32_t state_size, bool greedy, int32_t* action,
                       dd_error* err)
{
	switch (a->kind)
	{
	case PA_AGENT_FIXED: *action = a->action; return DD_OK;
	case PA_AGENT_RANDOM:
		if (pa_rng_uniform(&a->rng) < a->flip)
		{
			a->held = pa_rng_index(&a->rng, PA_ACTION_COUNT);
		}
		*action = a->held;
		return DD_OK;
	case PA_AGENT_CROSSOVER:
	{
		const double trend = state[a->column];
		if (trend > a->threshold)
		{
			*action = pa_position_to_action(1);
		}
		else if (trend < -a->threshold)
		{
			*action = pa_position_to_action(-1);
		}
		else
		{
			/* Inside the dead band, keep whatever we already hold. */
			*action = pa_position_to_action(pa_held_position(state, state_size));
		}
		return DD_OK;
	}
	case PA_AGENT_BREAKOUT:
	{
		/* Distance beyond the previous session's high, in previous-day ranges. */
		const double beyond = state[a->column];
		const int32_t held = pa_held_position(state, state_size);
		*action = beyond > a->threshold || (held > 0 && beyond > 0.0) ? pa_position_to_action(1)
		                                                              : pa_position_to_action(0);
		return DD_OK;
	}
	case PA_AGENT_QTABLE:
	{
		const int32_t index = pa_discretise(a, state);
		if (!greedy && pa_rng_uniform(&a->rng) < pa_agent_exploration(a))
		{
			*action = pa_rng_index(&a->rng, PA_ACTION_COUNT);
		}
		else
		{
			*action = pa_best_action(a, index);
		}
		return DD_OK;
	}
	case PA_AGENT_DQN: return pa_dqn_act(a, state, state_size, greedy, action, err);
	case PA_AGENT_ENSEMBLE: return pa_ensemble_act(a, state, state_size, greedy, action, err);
	}
	return pa_fail(err, DD_INVALID_ARGUMENT, "unknown agent kind");
}

static void pa_qtable_observe(pa_agent* a, const double* state, int32_t action, double reward, const double* next,
                              bool done)
{
	const int32_t index = pa_discretise(a, state);
	const int32_t next_index = pa_discretise(a, next);
	a->visits[index] += 1;
	a->steps += 1;

	const double bootstrap =
		done ? 0.0
			 : a->tabular.discount * a->q[(size_t)next_index * PA_ACTION_COUNT + (size_t)pa_best_action(a, next_index)];
	const double target = reward * a->tabular.reward_scale + bootstrap;
	double* value = &a->q[(size_t)index * PA_ACTION_COUNT + (size_t)action];
	const double error = target - *value;
	*value += a->tabular.learning_rate * error;
	a->loss += (error * error - a->loss) * 0.001;
}

static dd_status pa_dqn_train_batch(pa_agent* a, dd_error* err)
{
	const int32_t n = a->dqn.batch_size;
	const size_t width = (size_t)a->state_size;
	for (int32_t b = 0; b < n; b += 1)
	{
		const int32_t i = pa_rng_index(&a->rng, a->stored);
		a->batch_index[b] = i;
		memcpy(a->batch_states + (size_t)b * width, a->replay_states + (size_t)i * width, width * sizeof(double));
		memcpy(a->batch_next + (size_t)b * width, a->replay_next + (size_t)i * width, width * sizeof(double));
	}

	/* Double DQN: the online net picks the action, the target net scores it. Weights do not move inside a batch, so
	   the three passes can be grouped. */
	dd_status st = pa_network_forward_batch(&a->online, a->batch_next, n, err);
	if (st != DD_OK)
	{
		return st;
	}
	for (int32_t b = 0; b < n; b += 1)
	{
		a->batch_pick[b] = pa_argmax(pa_network_output_row(&a->online, b));
	}
	st = pa_network_forward_batch(&a->target, a->batch_next, n, err);
	if (st != DD_OK)
	{
		return st;
	}
	for (int32_t b = 0; b < n; b += 1)
	{
		const int32_t i = a->batch_index[b];
		a->batch_target[b] = a->replay_rewards[i];
		if (a->replay_dones[i] == 0)
		{
			a->batch_target[b] += a->dqn.discount * pa_network_output_row(&a->target, b)[a->batch_pick[b]];
		}
	}
	st = pa_network_forward_batch(&a->online, a->batch_states, n, err);
	if (st != DD_OK)
	{
		return st;
	}

	memset(a->batch_grad, 0, (size_t)n * PA_ACTION_COUNT * sizeof(double));
	const double d = a->dqn.huber_delta;
	double batch_loss = 0.0;
	for (int32_t b = 0; b < n; b += 1)
	{
		const int32_t action = a->replay_actions[a->batch_index[b]];
		const double error = pa_network_output_row(&a->online, b)[action] - a->batch_target[b];
		/* Huber, so one violent bar cannot dominate the update. */
		a->batch_grad[(size_t)b * PA_ACTION_COUNT + (size_t)action] = pa_clamp(error, -d, d);
		batch_loss += fabs(error) <= d ? 0.5 * error * error : d * (fabs(error) - 0.5 * d);
	}
	st = pa_network_accumulate_batch(&a->online, a->batch_grad, n, err);
	if (st == DD_OK)
	{
		st = pa_network_step(&a->online, err);
	}
	if (st == DD_OK)
	{
		a->loss += (batch_loss / (double)n - a->loss) * 0.01;
	}
	return st;
}

static dd_status pa_dqn_observe(pa_agent* a, const double* state, int32_t action, double reward, const double* next,
                                bool done, dd_error* err)
{
	const size_t width = (size_t)a->state_size;
	const size_t base = (size_t)a->cursor * width;
	memcpy(a->replay_states + base, state, width * sizeof(double));
	memcpy(a->replay_next + base, next, width * sizeof(double));
	a->replay_actions[a->cursor] = action;
	a->replay_rewards[a->cursor] = reward * a->dqn.reward_scale;
	a->replay_dones[a->cursor] = done ? 1 : 0;

	a->cursor = (a->cursor + 1) % a->dqn.replay_capacity;
	if (a->stored < a->dqn.replay_capacity)
	{
		a->stored += 1;
	}
	a->steps += 1;

	dd_status st = DD_OK;
	if (a->stored >= a->dqn.replay_warmup && a->steps % a->dqn.train_every == 0)
	{
		st = pa_dqn_train_batch(a, err);
	}
	if (st == DD_OK && a->steps % a->dqn.target_sync == 0)
	{
		st = pa_network_copy_from(&a->target, &a->online, err);
	}
	return st;
}

dd_status pa_agent_observe(pa_agent* a, const double* state, int32_t action, double reward, const double* next,
                           bool done, int32_t state_size, dd_error* err)
{
	switch (a->kind)
	{
	case PA_AGENT_QTABLE: pa_qtable_observe(a, state, action, reward, next, done); return DD_OK;
	case PA_AGENT_DQN:
		if (state_size != a->state_size)
		{
			return pa_fail(err, DD_INVALID_ARGUMENT, "network input width mismatch");
		}
		return pa_dqn_observe(a, state, action, reward, next, done, err);
	case PA_AGENT_FIXED:
	case PA_AGENT_RANDOM:
	case PA_AGENT_CROSSOVER:
	case PA_AGENT_BREAKOUT:
	case PA_AGENT_ENSEMBLE: break;
	}
	return DD_OK;
}

void pa_agent_begin_episode(pa_agent* a)
{
	switch (a->kind)
	{
	case PA_AGENT_RANDOM: a->held = 1; break;
	case PA_AGENT_ENSEMBLE:
		for (size_t i = 0; i < a->member_count; i += 1)
		{
			pa_agent_begin_episode(a->members[i]);
		}
		break;
	case PA_AGENT_FIXED:
	case PA_AGENT_CROSSOVER:
	case PA_AGENT_BREAKOUT:
	case PA_AGENT_QTABLE:
	case PA_AGENT_DQN: break;
	}
}

dd_status pa_agent_end_epoch(pa_agent* a, dd_error* err)
{
	if (a->kind == PA_AGENT_DQN && a->dqn.lr_decay != 1.0)
	{
		return pa_network_scale_learning_rate(&a->online, a->dqn.lr_decay, err);
	}
	return DD_OK;
}

static dd_status pa_qtable_save(const pa_agent* a, const char* path, dd_error* err)
{
	pa_text t;
	pa_text_init(&t, a->alloc);
	pa_text_cstr(&t, "state,visits,q_short,q_flat,q_long,policy\n");
	for (int32_t s = 0; s < a->states; s += 1)
	{
		const double* q = &a->q[(size_t)s * PA_ACTION_COUNT];
		pa_text_i64(&t, s);
		pa_text_char(&t, ',');
		pa_text_i64(&t, a->visits[s]);
		for (int32_t i = 0; i < PA_ACTION_COUNT; i += 1)
		{
			pa_text_char(&t, ',');
			pa_text_g(&t, q[i]);
		}
		pa_text_char(&t, ',');
		pa_text_cstr(&t, pa_action_name(pa_best_action(a, s)));
		pa_text_char(&t, '\n');
	}
	dd_status st = DD_OK;
	if (t.failed)
	{
		st = pa_fail(err, DD_NO_MEMORY, "out of memory writing the policy");
	}
	else
	{
		const dd_view_u8 bytes = {(const uint8_t*)t.p, t.len};
		st = pa_write_file(path, bytes, err);
	}
	pa_text_free(&t);
	return st;
}

dd_status pa_agent_save(const pa_agent* a, const char* path, dd_error* err)
{
	switch (a->kind)
	{
	case PA_AGENT_QTABLE: return pa_qtable_save(a, path, err);
	case PA_AGENT_DQN: return pa_network_save(&a->online, path, err);
	case PA_AGENT_FIXED:
	case PA_AGENT_RANDOM:
	case PA_AGENT_CROSSOVER:
	case PA_AGENT_BREAKOUT:
	case PA_AGENT_ENSEMBLE: break;
	}
	return DD_OK;
}

int32_t pa_agent_state_count(const pa_agent* a)
{
	return a->states;
}

int32_t pa_agent_visited_states(const pa_agent* a)
{
	int32_t count = 0;
	for (int32_t s = 0; s < a->states; s += 1)
	{
		if (a->visits[s] > 0)
		{
			count += 1;
		}
	}
	return count;
}

const pa_network* pa_agent_network(const pa_agent* a)
{
	return a->kind == PA_AGENT_DQN ? &a->online : NULL;
}
