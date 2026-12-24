package unit

import (
	"context"
	"crypto/rand"
	"errors"
	"strconv"
	"strings"
	"time"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
)

type jobKind struct{ action, keep string }

var (
	jobInstall       = jobKind{"install", "1"}
	jobUninstall     = jobKind{"uninstall", "0"}
	jobUninstallKeep = jobKind{"uninstall", "1"}
)

func (k jobKind) vars() []shVar {
	return []shVar{{"JOB_ACTION", k.action}, {"JOB_KEEP", k.keep}}
}

// What the job wrote about the unit when it failed.
var jobStates = map[string]string{
	"unchanged":              "Nothing was changed on the head unit.",
	"rolled_back":            "The previous version is installed again.",
	"not_installed":          "The incomplete installation was removed. CarPlay is not installed.",
	"rolled_back_writable":   "The previous version is installed again. " + stillWritable,
	"not_installed_writable": "The incomplete installation was removed. CarPlay is not installed. " + stillWritable,
	"partial":                "The previous state could NOT be restored completely. Do not restart the head unit; try again.",
}

// The way back worked, but / could not be made read-only again (iDrive still maps a removed plugin).
const stillWritable = "The system partition could not be made read-only again: restart the head unit before you drive."

const unknownState = "The job ended without a result. The state of the head unit is not known; connect again and check."

func jobFailed(state, log string) error {
	text, ok := jobStates[state]
	if !ok {
		text = unknownState
	}
	return api.E(api.ErrInstallFailed, strings.TrimSpace(text+"\n"+lastLines(log, 15)))
}

// runJob starts the job script on the unit and follows it. The script does not need the connection.
func (c *Client) runJob(ctx context.Context, kind jobKind, r reports) error {
	job := script("common") + script("job")
	id := rand.Text()
	vars := append(kind.vars(), shVar{"JOB_ID", id}, shVar{"JOB_SIZE", strconv.Itoa(len(job))})
	res, err := c.command(ctx, longCommand, remote("launch", vars...), strings.NewReader(job))
	started := err == nil && strings.Contains(res.out, "@@started")
	switch {
	case err != nil:
		// It may have started: ask for it below.
		r.log("the connection was lost while the job was starting")
	case strings.Contains(res.out, "@@busy"):
		return api.E(api.ErrJobRunning, "")
	case !started:
		return failed("start", res)
	}

	limit := time.Now().Add(c.jobLimit)
	f := &follower{r: r}
	for {
		p, err := c.poll(ctx, id)
		if err != nil {
			return f.fail(err)
		}
		f.log(p.log, p.run != "running")
		switch {
		case p.run == "none" && !started:
			return f.fail(api.E(api.ErrConnectionLost, "The job did not start. Nothing was changed on the head unit."))
		case p.run == "none":
			return f.fail(api.E(api.ErrInstallFailed, "The head unit restarted during the job. "+unknownState))
		case p.code == "0":
			f.success()
			return nil
		case p.code != "":
			f.undone = p.state == "unchanged" || strings.HasPrefix(p.state, "rolled_back") || strings.HasPrefix(p.state, "not_installed")
			return f.fail(jobFailed(p.state, f.text))
		case p.run != "running":
			return f.fail(jobFailed("", f.text))
		case time.Now().After(limit):
			return f.fail(api.E(api.ErrJobRunning, "The job is still running on the head unit."))
		}
		started = true
		time.Sleep(c.pollEvery)
	}
}

type polled struct{ run, code, state, log string }

// poll asks for the job's state. After a broken connection it tries for a while to come back.
func (c *Client) poll(ctx context.Context, id string) (polled, error) {
	until := time.Now().Add(c.reconnectFor)
	for {
		tctx, cancel := context.WithDeadline(ctx, until.Add(shortCommand))
		res, err := c.command(tctx, shortCommand, remote("poll", shVar{"JOB_ID", id}), nil)
		cancel()
		if err == nil {
			head, log, _ := strings.Cut(res.out, "\n")
			f := strings.Fields(head)
			if len(f) == 4 && f[0] == "@@job" {
				return polled{f[1], strings.Trim(f[2], "-"), strings.Trim(f[3], "-"), log}, nil
			}
			err = errors.New("unexpected answer: " + head)
		}
		if errors.Is(err, errTimeout) {
			c.dropLink()
		}
		var e *api.Error
		if errors.As(err, &e) && e.Code != api.ErrConnectionLost {
			// Another host key or password, or the user disconnected.
			return polled{}, api.E(api.ErrConnectionLost, e.Error())
		}
		if time.Now().After(until) {
			return polled{}, api.E(api.ErrConnectionLost, err.Error())
		}
		time.Sleep(c.pollEvery)
	}
}

// dropLink closes a connection that does not answer. The next command opens a new one.
func (c *Client) dropLink() {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.link != nil {
		c.link.close()
	}
}

// follower turns the job's log into progress events and log lines.
type follower struct {
	r    reports
	text string // the log without the step marks
	seen int    // bytes already reported
	step string // the running step

	undone bool // the job failed, but the unit is back in its old state
}

func (f *follower) log(all string, last bool) {
	if len(all) < f.seen {
		return
	}
	rest := all[f.seen:]
	if !last { // the last line can be incomplete
		rest = rest[:strings.LastIndexByte(rest, '\n')+1]
	}
	f.seen += len(rest)
	for line := range strings.Lines(rest) {
		if m, ok := strings.CutPrefix(line, "@@step "); ok {
			if w := strings.Fields(m); len(w) == 2 {
				f.mark(w[0], w[1])
			}
			continue
		}
		f.text += line
		f.r.log(line)
	}
}

func (f *follower) mark(step, state string) {
	if state == "done" {
		f.r.step(step, "done", 100)
		f.step = ""
		return
	}
	if f.step != "" && f.step != step {
		f.r.step(f.step, "failed", -1)
	}
	f.step = step
	f.r.running(step)
}

func (f *follower) success() {
	if f.step != "" {
		f.r.step(f.step, "done", 100)
	}
}

func (f *follower) fail(err error) error {
	step := f.step
	if step == "" {
		step = "install"
	}
	if step == "restore" && f.undone {
		f.r.step(step, "done", 100)
		return err
	}
	f.r.step(step, "failed", -1)
	return err
}
