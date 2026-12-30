#pragma once

#include "Features/RemoteControl/GpuCounters.h"

#include <cstdint>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

/**
 * @brief GPU traces: a named template (ranges, metric groups, repeats, report groups) run to one report.
 *
 * Templates are built in (BuiltInTemplates) or *.json files in TemplateDirectory(). A file holds one template or an array of them:
 *   { "name": "z-prepass", "extends": "dclf-barriers", "description": "...",
 *     "ranges": ["Depth", "cs.dclf.z.*"],          // replaces the base's; "addRanges" appends to them instead
 *     "metrics": ["gpu__time_duration", "sm__throughput:throughput"],   // ParseMetric's form. One group; or "metricGroups":
 *     "metricGroups": [{ "name": "units", "metrics": [...] }],
 *     "samples": 4, "repeats": 3, "startFrame": 3000,
 *     "groups": [{ "name": "Z-prepass", "ranges": ["cs.dclf.z.*"] }] }  // replaces the base's; "addGroups" prepends
 * The other keys are Template's fields: source, spans, seriesFile, and the convergence keys from confidence to maxRepeats.
 *
 * A report has a row per measured range. A row belongs to the first report group with a filter matching it, and a group sums its rows.
 * A sample whose frame total is beyond 1.5x the median's is a hitch (a pipeline compile, a streaming spike): dropped and counted.
 * Warnings name what a trace could not see. Every row and group also carries TraceStatistics.h's statistics of its per-sample time.
 *
 * Two sources ("source"):
 * - "nvperf" (the default): hardware counter captures, one per metric group, each repeats times. A row's time and metrics are medians
 *   over the samples of every capture; a sample without the range counts as 0 time. With maxRepeats above repeats, further rounds of
 *   every group run until each row's and group's time converged, up to maxRepeats rounds.
 * - "timestamps": OpenRenderGraph's pass timestamps (RenderGraph/GpuTimingSource.h): every frame is a sample of every pass and barrier batch
 *   (cs.org.barrier.<where>.<pass>), on every queue. Kept recordings need a graph rebuild to carry them. Then settlingFrames frames are
 *   discarded, and every frame is sampled until all converged, maxSamples frames or timeoutFrames presents. A row's time is the mean
 *   per frame. A range on another queue is its own row ("<name> [compute]"), left out of the groups and the total: it overlaps the
 *   graphics queue's work. A part of a pass is its own row too, left out of the total and of a group that holds whole passes. "metrics",
 *   "samples" and "repeats" do not apply.
 *
 * A successful report is logged and written to ReportDirectory() as <label>.json and <label>.txt. Compared with a baseline (an earlier
 * report's label) it shows each difference, marked '*' when the means differ by more than their confidence intervals combined.
 *
 * Headless: CS_NVPERF_TEMPLATE=<name> runs a trace once a game loaded. CS_NVPERF_LABEL and CS_NVPERF_BASELINE name its report and the
 * one to compare with. CS_NVPERF_START_FRAME, _SAMPLES, _REPEATS, _MAX_REPEATS, _MIN_SAMPLES, _MAX_SAMPLES and _HALF_WIDTH (relative)
 * override the template's values. startFrame counts from the first present after the load: on the main menu and loading screens the
 * graph is not rebuilt, so a capture there would measure recordings without ranges.
 */
namespace GpuCounters::Trace
{
	struct MetricGroup
	{
		std::string name;
		std::vector<std::string> metrics;  // ParseMetric's form
	};

	struct ReportGroup
	{
		std::string name;
		std::vector<std::string> ranges;  // filters, as CaptureConfiguration::ranges
	};

	/// Where a trace's times come from ("source").
	enum class TimingSource
	{
		NvPerf,      // "nvperf"
		Timestamps,  // "timestamps"
	};

	struct Template
	{
		std::string name;
		std::string description;
		std::vector<std::string> ranges;  // empty: every outermost range (timestamps: every range)
		std::vector<MetricGroup> metricGroups;
		std::vector<ReportGroup> groups;
		// Timestamps: a row "span:<name>" each, the graphics queue's time from its ranges' first begin to their last end. Ranges overlap,
		// since one begins before the work ahead of it has drained: their sum counts some work twice, a span only once. Out of the total
		// and the groups.
		std::vector<ReportGroup> spans;
		// Timestamps: a CSV in ReportDirectory() with a line per sampled frame, hitches flagged, and a column per series, for what a mean
		// hides (a bimodal range, a period). Empty: none.
		std::string seriesFile;
		std::uint32_t samples = 4;
		std::uint32_t repeats = 1;
		std::uint64_t startFrame = 2000;  // headless: presents after a game loaded (DCLF compiles in the first ones)
		std::filesystem::path source;     // empty: built in
		TimingSource timingSource = TimingSource::NvPerf;
		// Convergence (TraceStatistics.h): timestamps always; NvPerf when maxRepeats > repeats.
		double confidence = 0.95;
		double relativeHalfWidth = 0.02;
		double absoluteHalfWidthUs = 1.0;
		std::uint32_t minSamples = 30;
		std::uint32_t maxSamples = 3000;     // timestamps
		std::uint32_t maxRepeats = 0;        // NvPerf: rounds at most. 0: repeats, fixed
		std::uint32_t settlingFrames = 120;  // timestamps
		std::uint32_t timeoutFrames = 6000;  // timestamps: presents
	};

	/// A series' statistics (TraceStatistics.h), in microseconds.
	struct SeriesStats
	{
		double meanUs = 0.0;
		double ciUs = std::numeric_limits<double>::quiet_NaN();  // the mean's confidence interval half-width
		double medianUs = 0.0, p05Us = 0.0, p95Us = 0.0;
		double effectiveSamples = 0.0;
		std::uint32_t madOutliers = 0;
		bool converged = false;
	};

	struct Row
	{
		std::string name;
		std::string group;    // its report group, or empty
		std::string queue;    // timestamps: "graphics", "compute" or "copy"; NvPerf: empty
		bool nested = false;  // timestamps: a part of a pass
		double occurrencesPerFrame = 0.0;
		double timeUs = 0.0;  // NvPerf: the median; timestamps: the mean
		double timeMinUs = 0.0, timeMaxUs = 0.0;
		std::uint32_t samples = 0;              // samples it was measured in
		std::map<std::string, double> metrics;  // MetricLabel -> median
		SeriesStats stats;
	};

	struct GroupRow
	{
		std::string name;
		double timeUs = 0.0;
		std::uint32_t ranges = 0;
		SeriesStats stats;  // of the group's per-sample sum
	};

	struct Report
	{
		std::string templateName, label, chipName;
		TimingSource timingSource = TimingSource::NvPerf;
		bool success = false;
		bool converged = false;                            // every row and group
		double confidence = 0.0, relativeHalfWidth = 0.0;  // the target
		std::string error;
		std::uint64_t startFrame = 0, endFrame = 0;
		std::uint32_t captures = 0, failedCaptures = 0, samples = 0, outlierSamples = 0;
		std::uint32_t droppedFrames = 0;        // timestamps: frames whose epochs did not all come back
		std::vector<std::string> metricLabels;  // in the template's order
		std::vector<Row> rows;                  // by time, descending
		std::vector<GroupRow> groups;           // in the template's order, then "other"
		double totalUs = 0.0;                   // every row's time
		std::vector<std::string> warnings;
		std::filesystem::path jsonPath, textPath;
		std::shared_ptr<const Report> baseline;  // the report it was compared with
	};

	enum class State
	{
		Idle,
		Running,
		Done,
		Failed,
	};

	struct Status
	{
		State state = State::Idle;
		std::string templateName, label;
		std::uint32_t capture = 0, captures = 0;  // the capture in flight is 1-based
		std::string phase;                        // e.g. "units, repeat 2 of 3"
		std::string error;
		// As of the last convergence check: rows and groups converged, and the one furthest from it.
		bool convergence = false;
		std::uint32_t samples = 0, minSamples = 0, maxSamples = 0;
		std::uint32_t converged = 0, series = 0;
		std::string worst;
		double worstRelativeHalfWidth = 0.0, targetRelativeHalfWidth = 0.0;
	};

	/// A file's template replaces a built-in one of the same name.
	std::vector<Template> Templates();
	/// Reads TemplateDirectory() again. @return Each file's error, joined (empty: none).
	std::string ReloadTemplates();
	std::filesystem::path TemplateDirectory();
	std::filesystem::path ReportDirectory();
	/// The labels of the saved reports, newest first.
	std::vector<std::string> SavedReports();
	/// A saved report by its label or file name.
	std::shared_ptr<const Report> LoadReport(std::string_view label, std::string& error);

	/// Starts a trace. a_label names its report (empty: the template's name); a_baseline is a report to compare it with (empty: none).
	/// Fails while a trace runs, and waits for a single capture that does. Any thread.
	bool Start(std::string_view templateName, std::string_view label, std::string_view baseline, std::string& error);
	/// Start with a template as JSON text in a file's form, not added to Templates().
	bool StartInline(std::string_view templateJson, std::string_view label, std::string_view baseline, std::string& error);
	std::string ReportToJson(const Report& report);
	void Cancel();
	Status GetStatus();
	std::shared_ptr<const Report> Latest();
	std::string FormatReport(const Report& report);

	/// Whether CS_NVPERF_TEMPLATE requests a headless trace.
	bool EnvironmentRequested();
	/// Render thread, from GpuCounters::OnPresentEnd.
	void OnPresentEnd(std::uint64_t presents);
	/// SKSE's kPostLoadGame, any thread: a headless trace's startFrame counts from the next present.
	void OnGameLoaded();
}

#if defined(CS_RELEASE_PROFILE)
// Release builds compile the traces out with the GPU counters.
namespace GpuCounters::Trace
{
	inline std::vector<Template> Templates() { return {}; }
	inline std::string ReloadTemplates() { return "GPU counter traces are not in Release builds"; }
	inline std::filesystem::path TemplateDirectory() { return {}; }
	inline std::filesystem::path ReportDirectory() { return {}; }
	inline std::vector<std::string> SavedReports() { return {}; }
	inline std::shared_ptr<const Report> LoadReport(std::string_view, std::string& error)
	{
		error = "GPU counter traces are not in Release builds";
		return nullptr;
	}
	inline bool Start(std::string_view, std::string_view, std::string_view, std::string& error)
	{
		error = "GPU counter traces are not in Release builds";
		return false;
	}
	inline bool StartInline(std::string_view, std::string_view, std::string_view, std::string& error)
	{
		error = "GPU counter traces are not in Release builds";
		return false;
	}
	inline std::string ReportToJson(const Report&) { return {}; }
	inline void Cancel() {}
	inline Status GetStatus() { return {}; }
	inline std::shared_ptr<const Report> Latest() { return nullptr; }
	inline std::string FormatReport(const Report&) { return {}; }
	inline bool EnvironmentRequested() { return false; }
	inline void OnPresentEnd(std::uint64_t) {}
	inline void OnGameLoaded() {}
}
#endif
