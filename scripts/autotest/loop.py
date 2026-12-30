"""Product-independent campaign CLI. Hardware authority is never parsed from input."""
from pathlib import Path
import uuid

from . import campaign, candidate, planning, execution, evaluation
from .common import Stop, require, save


def arguments(parser, argv):
    operations = parser.add_subparsers(dest="operation",required=True)
    for name in ("init","propose","prepare","run","evaluate","status","handoff","stop","resume","replay"):
        p = operations.add_parser(name)
        p.add_argument("--json",action="store_true")
        if name != "replay":
            p.add_argument("--campaign",type=Path,required=True)
        if name in ("replay","evaluate"):
            p.add_argument("--gate",action="store_true")
        if name == "replay":
            p.add_argument("--output",type=Path,required=True)
            p.add_argument("--input",type=Path,action="append",required=True)
        if name == "init":
            p.add_argument("--policy",type=Path,required=True)
            p.add_argument("--baseline",type=Path,action="append",default=[])
            p.add_argument("--recovery",type=Path)
        if name == "propose":
            p.add_argument("--hypothesis",type=Path,required=True)
            p.add_argument("--diff",type=Path,required=True)
        if name in ("prepare","run"):
            group = p.add_mutually_exclusive_group(required=name=="prepare")
            group.add_argument("--no-write",dest="mode",action="store_const",const="read")
            group.add_argument("--allow-flash",dest="mode",action="store_const",const="flash")
        if name == "prepare":
            p.add_argument("--continue-on-performance-fail",action="store_true")
        if name == "run":
            p.add_argument("--plan-id",required=True)
            p.add_argument("--execute",action="store_true")
        if name == "resume":
            p.add_argument("--reviewed",action="store_true",required=True)
    options = [x.split("=")[0] for x in argv if x.startswith("--") and
               x.split("=")[0] not in ("--input","--baseline")]
    require(len(set(options))==len(options),"DUPLICATE_OPTION",2)
    args = parser.parse_args(argv)
    if args.operation=="run":
        require(args.execute == bool(args.mode),"PERMISSION_FLAGS",2)
    return args


def resume(c):
    s = c.state
    require(s["state"] not in ("MANUAL_REVIEW","INTENT") and not s["active"],"MANUAL_REVIEW",8)
    stop = c.root/"STOP"
    if s["state"]=="FAILED":
        require(s["stop_reason"] in ("BUILD_FAILED","INVALID_MEASUREMENT") and s["failures"]<2,
                "TERMINAL",8)
    else:
        require(stop.is_file() and not s["stop_reason"],"NOT_RESUMABLE",8)
    if s["state"]=="PLANNED":
        require(not any(c.folder.glob("session-*/execution-*")) and
                not any(c.folder.glob("session-*/trial-*/delivery")),"MANUAL_REVIEW",8)
    if stop.exists():
        stop.rename(c.root/("reviewed-"+uuid.uuid4().hex))
        campaign.sync(c.root)
    c.record(s["state"],stop_reason=None,reviewed=True)


def process(args,out):
    op = args.operation
    out.update(operation=op)
    if op=="replay":
        report=evaluation.replay(args.input,args.output)
        out.update(report,artifacts=[str(args.output)],next_actions=["REVIEW"])
        return gate(report) if args.gate else 0
    root=campaign.external(args.campaign)
    if op=="stop":
        config=campaign.load(root/"campaign.json")
        require(config["root"]==str(root),"CAMPAIGN")
        try:
            save(root/"STOP",dict(request=uuid.uuid4().hex))
        except FileExistsError:
            pass
        out.update(campaign_id=config["campaign_id"],state="STOPPED",stop_reason="STOP_REQUESTED",
                   next_actions=["REVIEW_STOP"])
        return 0
    if op=="init":
        c=candidate.init(root,campaign.load(args.policy),args.baseline,args.recovery)
        out.update(c.view())
        return 0
    with campaign.locked(root) as c:
        require(c.state.get("initialized"),"MANUAL_REVIEW",8)
        try:
            if op=="resume":
                resume(c)
            elif op=="propose":
                candidate.propose(c,campaign.load(args.hypothesis),campaign.load(args.diff))
            elif op=="prepare":
                planning.prepare(c,args.mode=="flash",args.continue_on_performance_fail)
                out["plan"]=campaign.load(c.folder/"plan.json")
            elif op=="run":
                out["plan"]=execution.run(c,args.plan_id,args.execute,args.mode)
                if not args.execute:
                    out["status"]="DRY_RUN"
            elif op=="evaluate":
                c.guard()
                report=evaluation.evaluate(c)
                out["report"]=report
                if args.gate:
                    return gate(report)
            elif op=="handoff":
                campaign.publish(root/"handoff.json",c.view())
                campaign.publish(root/"reports/shared.json",c.shared())
            if c.state["state"]=="MANUAL_REVIEW":
                raise Stop("MANUAL_REVIEW",8)
        except Stop as exc:
            if str(exc)=="MANUAL_REVIEW" and c.state["state"]!="MANUAL_REVIEW":
                c.record("MANUAL_REVIEW",stop_reason="UNRESOLVED_DELIVERY")
            raise
        finally:
            out.update(c.view())
            if op == "evaluate" and "report" in out:
                out["decision"] = out["report"]["decision"]
                if "historical" in out["report"]:
                    out.update(rule_version=None, next_actions=["HUMAN_REVIEW"])
    return 0


def gate(report):
    if report["decision"]=="STOP":
        return 8
    counts=report["counts"]
    if counts["invalid"]:
        return 6
    if counts["fail"]:
        return 7
    return 0 if report["decision"]=="ACCEPT" else 6
