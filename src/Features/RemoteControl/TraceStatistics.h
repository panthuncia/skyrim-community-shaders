#pragma once

#include <cmath>
#include <cstdint>
#include <vector>

/**
 * @brief The statistics of the traces (GpuCountersTrace.h), from BasicTelemetry's StatisticalSampler: the mean with a Student-t
 * confidence interval, whose standard error uses the Newey-West long-run variance. So autocorrelated frames count only as the
 * effective samples they are worth. Outliers by median absolute deviation are counted, never dropped.
 *
 * A series converges with at least minSamples samples and effective samples, and an interval half-width within relativeHalfWidth of
 * its mean or within absoluteHalfWidth (a range of a few microseconds never reaches a relative target).
 */
namespace GpuCounters::Trace::Statistics
{
	struct Config
	{
		double confidence = 0.95;
		double relativeHalfWidth = 0.02;
		double absoluteHalfWidth = 1.0;  // in the series' unit
		std::uint32_t minSamples = 30;
		std::uint32_t maxSamples = 5000;
	};

	struct Summary
	{
		std::uint32_t samples = 0;
		double effectiveSamples = 0.0;
		double mean = 0.0, median = 0.0, p05 = 0.0, p95 = 0.0;
		double halfWidth = 0.0;  // of the mean's confidence interval
		std::uint32_t madOutliers = 0;
		bool converged = false;
	};

	Summary Summarize(const std::vector<double>& a_samples, const Config& a_config);
	/// Confidence in (0, 1), 2 <= minSamples <= maxSamples, half-widths >= 0.
	Config ClampConfig(Config a_config);
	/// Whether two means differ by more than their confidence intervals combined (sqrt(a^2 + b^2) of the half-widths).
	inline bool Significant(double a_mean, double a_halfWidth, double a_baseMean, double a_baseHalfWidth)
	{
		return std::isfinite(a_halfWidth) && std::isfinite(a_baseHalfWidth) &&
		       std::abs(a_mean - a_baseMean) > std::sqrt(a_halfWidth * a_halfWidth + a_baseHalfWidth * a_baseHalfWidth);
	}
}
