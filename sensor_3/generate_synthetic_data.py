# generate_synthetic_data.py
import numpy as np
import pandas as pd

def generate(n=2000, seed=42):
    rng = np.random.RandomState(seed)
    # avg voltage between 6V and 14V (example battery systems)
    avg_voltage = rng.uniform(6.0, 14.0, n)
    # avg current 0 - 5 A typical hobby loads (skewed)
    avg_current = np.abs(rng.normal(loc=0.5, scale=0.8, size=n))
    avg_current = np.clip(avg_current, 0.0, 10.0)
    # avg_power = V * I with some measurement noise
    avg_power = avg_voltage * avg_current * (1 + rng.normal(0, 0.02, n))
    # usage hours per day: 0 - 24, skew towards small values
    usage_hours_per_day = np.clip(rng.exponential(scale=2.0, size=n), 0, 24)
    # load_motor_ratio: fraction [0,1]
    load_motor_ratio = rng.uniform(0, 1, n)
    # tariff in currency per kWh (choose varied tariffs)
    tariff = rng.choice([5.0, 6.5, 8.0, 9.5, 12.0], size=n)

    # monthly energy in kWh = (avg_power (W) * hours_per_day * 30) / 1000
    energy_kwh = avg_power * usage_hours_per_day * 30.0 / 1000.0

    # monthly bill = energy_kwh * tariff + small fixed charge + noise
    fixed_charge = rng.choice([20.0, 50.0, 75.0], size=n)
    noise = rng.normal(0, 0.05 * (energy_kwh * tariff + fixed_charge), n)
    monthly_bill = energy_kwh * tariff + fixed_charge + noise
    monthly_bill = np.maximum(monthly_bill, 0.0)

    df = pd.DataFrame({
        'avg_voltage': avg_voltage,
        'avg_current': avg_current,
        'avg_power': avg_power,
        'usage_hours_per_day': usage_hours_per_day,
        'load_motor_ratio': load_motor_ratio,
        'tariff': tariff,
        'energy_kwh': energy_kwh,
        'monthly_bill': monthly_bill
    })
    return df

if __name__ == "__main__":
    df = generate(3000)
    df.to_csv("synthetic_usage.csv", index=False)
    print("Saved synthetic_usage.csv with", len(df), "rows")
